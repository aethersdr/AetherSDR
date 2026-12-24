---
title: "Hermes-Lite 2"
slug: "/hermes-lite-2"
description: "AetherSDR can operate a Hermes-Lite 2 (HL2) over openHPSDR Protocol 1."
status: "Supported"
applies_to: ["Hermes-Lite 2"]
---

:::info[Status]

**Status:** Supported · **Applies to:** Hermes-Lite 2

:::

AetherSDR can operate a **Hermes-Lite 2** (HL2) over openHPSDR Protocol 1. The HL2 is **supported** in the desktop application: board id 6 over Ethernet, with gateware 74 ([#7257](https://github.com/aethersdr/AetherSDR/issues/7257)). **Windows is not yet certified**: no Windows `radiocert` run has been posted yet ([#5678](https://github.com/aethersdr/AetherSDR/issues/5678)). Other gateware, other boards, the wider Hermes-Lite family and aetherd remain experimental (see [Supported Radios](./supported-radios.md)). An HL2 on gateware 74 shows no EXPERIMENTAL badge. Other gateware, or a board that names itself in its gateware version (such as **SQUARE SDR 2 gateware**), shows the **EXPERIMENTAL** badge in the title bar and an "Experimental radio support" notice when you connect.

The HL2 has no on-board DSP, so AetherSDR does the demodulation, filtering, AGC, noise blanking, noise reduction and transmit modulation on your computer, using WDSP.

## Where to go next

- [Before You Transmit](./before-you-transmit.md) and [TX Controls](./tx-controls.md): SSB voice, CW, TUNE and data.
- [Aetherial Audio](./aetherial-audio.md): the transmit EQ, PROC and ALC that act on the HL2.
- [TCI Server](./tci-server.md) and [WSJT-X Integration](./wsjt-x-integration.md): FT8, WSPR and other data modes.
- [CAT Control](./cat-control.md): rigctl control, including RF gain.
- [CW Decoder](./cw-decoder.md), [RTTY Operation](./rtty-operation.md) and [AetherModem Packet Radio](./aethermodem-packet-radio.md).
- [TNF (Tracking Notch Filters)](./tnf-tracking-notch-filters.md) and [DSP Noise Mitigation](./dsp-noise-mitigation.md).
- [Memory Channels](./memory-channels.md): stored on this computer.

## Setup

### Connecting

The HL2 is found automatically on your LAN: open **File → Connect to Radio...** → **Nearby radios**, select it and click **Connect Selected Radio**. AetherSDR probes from every active IPv4 interface, so a computer with several network adapters finds the HL2 on the one it is connected to, and keeps using that interface for the session and its reconnects.

Across a VPN or another subnet, use **Connect by IP** with **Radio type:** set to **Hermes-Lite 2** (see [Manual Connection](./manual-connection.md)).

- **Connect to last radio on start up** works with the HL2.
- **Nickname:** right-click the radio in the list → **Set Nickname…** / **Clear Nickname** (no need to connect), or **Settings → Radio Setup... → Radio → Nickname:** while connected. HL2 nicknames are stored on this computer, keyed by the radio's MAC address.
- The very first connect on a computer spends a while planning its DSP filters; the app stays responsive while it does. The result is saved, so later connects are quick.
- The status bar shows the gateware version as major.minor, such as **Gateware 74.3** for stock Hermes-Lite 2 gateware. A SQUARE SDR 2 (minor version 52) and a SQUARE 3 (53) are named: **SQUARE SDR 2 gateware 75.52**. A first-generation SQUARE SDR runs stock HL2 gateware and shows as a Hermes-Lite 2.

On Linux and macOS, the WDSP filter-planning cache uses `XDG_CACHE_HOME` when
nonempty, otherwise `$HOME/.cache`. If both variables are unset or empty,
it uses the system temporary directory. On Windows, it uses `LOCALAPPDATA`,
with the same temporary-directory fallback. The cache file is
`aethersdr/wdsp-fftw-wisdom` beneath that directory.

### Board variant and hardware: HL2 Hardware

**Settings → Radio Setup... → HL2 Hardware** describes the physical radio. It appears while an HL2 is connected, and the settings are stored against that radio, except **CW Timing**, which is one setting for every HL2 on this computer.

| Group | Controls |
|-------|----------|
| **Local Audio** | **Codec:** **None — plain Hermes-Lite 2**, **AK4951 — HL2+ companion board**, or **SquareSDR 2 — codec on the mainboard**. A board with a codec can play receive audio on the radio's own speaker; **Speaker level:** sets it. A SQUARE SDR 2 with no codec chosen yet starts with **SquareSDR 2** selected and **Detected: SQUARE SDR 2 — suggested, not saved** beside it; choosing a codec, the selected one included, stores it, and any choice you have made, **None** included, is kept. With **AK4951 — HL2+ companion board**, a key or paddle on the radio's own key jack also plays the radio's sidetone on that output, at the CW pitch (200 to 2250 Hz) and sidetone level, and not when **Sidetone** is off. The radio's own keyer behind that jack takes AetherSDR's CW **Speed:** (60 WPM at most), **Iambic** on or off, **Iambic:** **A** or **B** and paddle **Swap:** (**Radio Setup → Phone & CW**), at normal weight, and the CW **Delay:** beside **Breakin** as its hang time: how long the radio stays in transmit after the last element, 0 to 1023 ms (a longer delay is sent as 1023 ms), with **Breakin** on or off. While AetherSDR is connected, these replace any keyer settings another program sent the radio. The companion board's microphone jack is then also a transmit input; see **Microphone input on an HL2+** under [Transmit](#transmit). |
| **Dither Bit** | **Dither bit** and **Random bit**. On some variants the first box is relabeled to what that board uses the line for (internal loudspeaker or band-voltage output). |
| **Companion Filter Board** | **Board:** **None — nothing on J16**, **N2ADR — receive and transmit**, or **N2ADR — transmit only**. **Receive through the N2ADR 3 MHz high-pass** adds the AM-broadcast high-pass on receive (80 m to 10 m). Choose **None** only when nothing is fitted, because then nothing filters the transmitter's harmonics. A SQUARE SDR 2 with no board chosen yet starts with **N2ADR — transmit only**, its own arrangement, selected and **Detected: SQUARE SDR 2 — suggested, not saved** beside it; as with the codec, choosing a board, the selected one included, stores it, and any choice you have made is kept. |
| **Reference Clock and Tuner** | **External 10 MHz reference at CL1** locks the radio to a reference such as a GPSDO instead of its crystal. CL1 expects a 3.3 V logic-level clock: pad a typical 5 V GPSDO output with at least 6 dB of 50 Ω attenuation. Lock is not read back. **Antenna tuner driven by the HL2 gateware** raises the tune request during TUNE for an AH-4-protocol ATU; leave it off for a tuner on the N2ADR IO board. |
| **CW Timing** | **Edge lead:** how long after the sidetone each CW element from AetherSDR's keyer goes on the air, 0 to 100 ms, default 40 ms. A shorter lead puts the RF closer to the sidetone, for break-in (QSK) on a computer that keeps up; it leaves less margin for the computer stalling. A stall longer than the lead delays the rest of that transmission and lengthens the space before it; dits and dahs keep their length. With **Break In** off, releasing MOX or PTT ends the transmission at once: an element whose sidetone ended less than the lead before the release can be cut short or not sent. A change made while transmitting applies from the next transmission. The lead is a setting of this computer: another HL2 connected at the same time picks the change up at its next connect. |
| **IO Board** | **Read IO Board Status** reads the N2ADR IO board once: firmware major version, EXTTR (high on receive), inputs In1 to In5, the antenna tuner register and the fault code. Nothing is read until you press it, and reading changes nothing on the board. With no board fitted it says **No IO board answered**. |

The HL2 IO board's amplifier control follows the band.

### Frequency calibration

**Settings → Radio Setup... → Calibration** corrects the HL2's crystal. It appears only on radios that cannot calibrate themselves.

1. Let the radio warm up for 15 minutes.
2. Pick a **Reference:** (WWV/WWVH 2.5–25 MHz, CHU 3.330 / 7.850 / 14.670 MHz, or **GPSDO / signal generator (custom)** with its frequency). Attenuate a GPSDO by at least 30 dB.
3. Zero-beat the reference with normal tuning, then click **Calibrate from Current VFO**.
4. Fine-tune with **Trim:** − / + (steps of 0.1, 1 or 10 Hz at 10 MHz), or type the **Error:** in ppb (±50,000 ppb). **Reset** returns to 0.

One value corrects every band, receive and transmit. It is stored per radio (by MAC), so a second HL2 does not inherit it. While **External 10 MHz reference at CL1** is on, the manual calibration is zeroed and disabled.

### Receive level calibration

**Settings → Radio Setup... → Calibration → Receive Level Calibration** sets the S-meter from a signal of known level.

1. Feed a signal of known level into the antenna input: a signal generator, or a source behind a known attenuator.
2. Tune the active slice so the signal falls inside the receive filter (CW or AM, or offset the dial in SSB), and let the S-meter settle with no overload showing.
3. Enter the level in **Known level:** and click **Calibrate to Signal**.

The panadapter and the squelch scale move by the same correction, but the panadapter draws a steady carrier about 6 dB above its S-meter reading, so read signal levels from the S-meter. The calibration does not change what you hear. It is stored per radio (by MAC), so a second HL2 does not inherit it. A reading that would put full scale more than 20 dB from the datasheet value is refused. **Reset to Default** returns to the datasheet scale.

## Receivers and Panadapters

- **Up to four receivers** (A–D), each with its own slice, panadapter, audio and S-meter. Add one with **Tools → Add Panadapter...**; close its pane to remove it.
- The receivers share one converter, so the **span (sample rate), LNA gain, band and antenna are radio-wide**. Mode, passband, AGC and frequency are per receiver. The RX antenna menu offers **ANT**, the one receive input; KiwiSDR receivers, when configured, are listed beside it.
- **After a restart** the receivers you had open come back, each with its own frequency, mode, passband, noise blanker, NR, ANF, APF, squelch, RIT/XIT, audio gain and pan, and transmit returns to the receiver that had it. If the span allows fewer receivers than you had, the others are kept and come back on a later connect with room for them, unless you add or close a receiver first.
- **Several receivers playing at once** are summed for your speakers and the radio's own codec. When the sum would pass full scale, the mix is turned down just enough and then eased back up, instead of clipping. One receiver alone is never changed, and each receiver's own audio for TCI and the decoders is taken before the mix.
- After disconnecting and reconnecting to the same HL2, transmit returns to the receiver that held it and uses that receiver’s mode and transmit passband. Each panadapter keeps its centre, as after a restart, unless its slice no longer fits in the middle 80 % of the span; then it is centred on the slice. Reconnecting does not key the radio.
- **Span** snaps to 48, 96, 192 or 384 kHz. Four receivers run up to 192 kHz, three at 384 kHz. **Use low bandwidth mode** caps the span at 96 kHz. Only the pane holding the TX slice (otherwise the first docked pane) has live span buttons; the others are dimmed with the reason.
- **Band buttons** switch the hardware filters and preamp as well as the frequency.
- **Spots** from the DX cluster, RBN, WSJT-X, POTA and manual entry are drawn on the panadapter. Right-click a spot → **Remove Spot**.
- **Display:** **FFT AVG** really averages (about 10 ms per step); at 0 the trace is unaveraged. Manual **Black Level** and waterfall **NB Blank** work. **WtrFall Rate** is a rate in rows per second. FFT FPS, FFT AVG, **Wt Avg** and the dBm range are remembered across restarts.
- **Tools → Wideband Bandscope...** shows one raw record of the whole converter band (0 to 38.4 MHz) on demand.

## RF Gain and the dBm Scale

- **RF gain** is the HL2's LNA, −12 to +48 dB. It is remembered per band; a band you have not visited starts at +20 dB.
- The dBm scale is derived from the LNA setting (full scale is +3 dBm at 0 dB LNA) until you calibrate the S-meter against a known signal (see [Receive level calibration](#receive-level-calibration)). The panadapter scale is not a calibrated measurement, even after that.
- Dragging the dBm scale or clicking its strip adjusts the display locally without an unsupported-command notice. The automatic noise-floor adjustment remains available.
- **Auto RF gain** adjusts the LNA from the measured wideband headroom, in 6 dB steps, across the full range. It is on by default for a radio with no saved setting, such as one this installation has not connected before; on or off, your choice is saved per radio and kept. If it cannot arm, the reason appears on the checkbox and in a notice.
- CAT `L RF` / `l RF` (rigctl) drive the panadapter RF gain across the same range; 0.5 is +18 dB.
- **While you transmit**, the HL2 holds its LNA at no more than **+8 dB**, so its own transmitter does not overdrive the receiver and draw a forest of false lines on the panadapter. The radio switches it at the transmit/receive edge and returns your RF gain on unkey. A gain already at or below +8 dB is not changed. With PureSignal on, PureSignal sets the gain while you transmit instead. Without PureSignal, the dBm scale follows the +8 dB cap. There is no setting for this.

> **Upgrading from an older version:**
> - A band you have not visited comes up at **+20 dB** LNA on every profile. A profile that carried a stuck lower value comes up hotter (26 dB in the reported case) on unvisited bands. Visited bands keep their gain.
> - At the default +20 dB LNA, a given squelch level gates **32 dB higher** than before. Where Auto squelch is not available, a slice in Auto drops to Manual at its manual level.
> - Selecting **DIGU** or **DIGL** now turns AGC off on that receiver.
> - A profile that ticked **Auto RF gain** (always refused before) now arms on its first connect, and runs in 6 dB steps.

## Receive

- **Panadapter centre:** panning stops at the supported centre range, 100 kHz to 38.4 MHz. At wide spans, the lower edge of the display stays at or above 0 Hz. Panning moves the receive window independently of the slice frequency.
- **Latency:** outside CW the receive filter runs at minimum phase, so audio returns 44 ms after an unmute. In CW, onset is 85 ms; a notch or a passband under 100 Hz lengthens the filter.
- After you unkey, receive stays muted through the transmit/receive turnaround, so you don't hear the PA's own carrier.
- **S-meter** reads WDSP's average level. It holds steady across key-down and unkey.
- **AM and SAM** audio is DC-blocked and clean.
- **FM** audio passes through WDSP's FM limiter, so it stays below full scale, open-squelch noise included. A 1 kHz tone at the full 5 kHz deviation plays at about 0.46 of full scale, with about 5% distortion (THD+N) from the minimum-phase receive filter.
- **CW:** the passband is centered on the signal marker (a real BFO at your CW pitch).

> **Upgrading from an older version:** receive audio is about 12 dB quieter at every AF gain setting: on the speaker, the radio's own codec, TCI and the decoders. If you turned a slice's AF gain down (to about 25) to stop strong stations distorting, you can turn it back up. FM plays about 8 dB quieter again (a full-deviation 1 kHz tone, 1.08 → 0.43 of full scale); raise the slice's AF gain or your listening level if it is too quiet.

> **Receive audio is mono (L = R) in every mode.** Anything that mixes left and right to one channel (TCI mono, the decoders, Linux DAX, RADE) now gets more level than before: about 3 dB in SSB, CW and data, and about 6 dB in DSB and in AM or SAM with the noise reduction or auto-notch on; if you set an application's input level (for example WSJT-X) against the old level, check it once.

### Receive filters

Choose filter presets in [RX Controls](./rx-controls.md) or the
[VFO flag's mode tab](./vfo-widget.md#mode-tab). In **FM**, the VFO offers widths
from **6K** to **20K** in 2 kHz steps; the compact RX applet shows the first six,
**6K** to **16K**. In **WBFM**, the passband control is disabled and the preset
row shows **Filter unavailable**.

Saved **CW/CWL** presets must straddle the signal marker: the low cut is
−6000 to −10 Hz and the high cut is +10 to +6000 Hz. Presets outside those
ranges are skipped; if none fit, the normal CW presets appear.

> **Upgrading from an older version:** a saved CW preset with both cuts on the
> same side of the marker is skipped. Recreate it with cuts on opposite sides
> of the marker, or choose a standard CW width.

### Squelch

The **SQL** button works per mode family:

- **FM:** a noise squelch, not a level gate. It opens when a signal quiets the receiver's noise, so the level at which a station opens it depends on how strong it is and on how hard it modulates. The threshold follows the receive filter width, so with no signal the closing point moves far less with width than it would otherwise: from level 15 noise alone keeps it closed at least half the time at every width from ±1500 to ±6000 Hz, and a narrower filter still needs a few more levels than a wide one to close it fully. Above ±6000 Hz (the FM default is ±8000) noise alone already keeps it closed from level 1. Below ±1500 Hz noise needs a higher setting to close it. A strongly modulated station closes the squelch at a lower setting than an unmodulated carrier of the same strength, and the width compensation does not change that. The **SQL** slider shows whether the gate is open: its fill dims while the squelch is closed, and its tooltip says **Gate open** or **Gate closed**.
- **AM, SAM, DSB, LSB, USB:** a level squelch with a threshold map measured on the HL2. It tracks RF gain dB for dB.
- **CW and data modes:** no squelch.

The panadapter SQL line and **Auto** squelch use the HL2's own scale.

### AGC and APF

- AGC mode and threshold are remembered across restarts.
- **AGC on:** the **AGC-T** slider sets the most gain the AGC may apply: 0.6 dB per step up to 65 (39 dB, the default), then faster, to 90 dB at 100. The higher it is, the louder weak signals come up, and with them the band noise between signals.
- **AGC off:** the **AGC-T** slider sets a fixed gain, 4–64 dB (10 dB by default). The AGC-off level is remembered per receiver.
- Selecting **DIGU** or **DIGL** turns AGC off on that receiver. Raise the AGC-off level if data audio is too quiet. A band-stack bookmark recalled into DIGU or DIGL also keeps AGC off, whatever AGC mode it stored.
- **APF**, the CW audio peaking filter, is centered on your CW pitch. Its toggle and level are in the P/CW pane.

> **Upgrading from an older version:** **AGC-T** above 65 gives more gain than before (at 100, 90 dB instead of 60 dB). A threshold or band-stack bookmark saved above 65 comes back louder; lower **AGC-T** if the noise between signals is too loud.

### RIT and XIT

RIT and XIT work per receiver, ±9999 Hz. When transmit passes to another receiver, that receiver's XIT applies.

### Notches and noise blanker

- **Manual notches:** right-click the panadapter → **Add TNF at X MHz**. Drag a notch sideways to move it and up or down to change its width; right-click it to remove it. Notches keep tracking as you tune, and are remembered across restarts. See [TNF (Tracking Notch Filters)](./tnf-tracking-notch-filters.md).
- **NB** cycles Off → **NB** → **NB2** → Off. Both run WDSP impulse blankers on the raw IQ, ahead of the demodulator, and both are held during transmit. **NB** silences each impulse; **NB2** reconstructs the blanked window from the samples either side, which sounds better when an impulse lands on a signal and worse when the noise is dense. While NB2 runs, an **NB2** fill selector appears under the DSP controls: **Zero**, **Sample hold**, **Mean hold**, **Hold sample** or **Interpolate**. Neither blanker is offered in FM.
- **NR** and **ANF** are on the VFO flag's **DSP** tab. They run WDSP's noise reduction (ANR) and auto notch (ANF) inside the receiver's own channel, ahead of the AGC, so TCI programs, decoders and aetherd get the processed audio as well as your speakers. Each receiver keeps its own setting and level, and both are remembered across restarts. NR is not offered in FM; ANF only in USB, LSB, DSB, AM and SAM, because in CW and the data modes the steady tone it removes is the signal. A setting you made in another mode comes back when you return to one where it runs.
- The **AetherRX** noise reduction methods (NR2, RN2 and the others) are a separate stage. They run later, on the audio your computer plays, and do not reach TCI programs or decoders. Both can run at once; see [DSP Noise Mitigation](./dsp-noise-mitigation.md).

## Transmit

- **SSB voice** uses WDSP's TXA modulator. The EQ, PROC, TX low/high cut, eSSB, ALC and compression gauges act on the HL2. PROC and its NOR / DX / DX+ setting drive the AetherTX compressor; see [Compressor](./aetherial-audio.md#compressor) for what each level sets.
- **Transmit timing:** at the start of an over, voice and data audio wait until one block (about 11 ms) plus about 43 ms of IQ is queued. That margin absorbs up to about 43 ms of accumulated delivery lateness; larger delays can still cause gaps. USB and LSB use a minimum-phase transmit filter; data modes keep linear phase. CW and TUNE bypass the queue hold.
- **While transmitting, the transmit setup cannot change.** A change of the TX slice's mode, the TX low/high cut, which slice transmits, or closing the panadapter that holds the TX slice is refused until you unkey, from the desktop, CAT and TCI alike. The panadapter shows why, for example "Mode can't change while transmitting.", and the controls go back to what is being transmitted. A TX cut set in USB or LSB is kept when you switch to a data mode between overs and applies again on return to USB or LSB. Unkeyed, a change applies at once.
- **TX filter-loss notice:** when transmitting from receiver A, AetherSDR can warn if the transmit audio is strongly attenuated through the modulator. The check uses a 40 dB threshold, so a narrow passband can still reduce audio without triggering a notice. It does not detect this loss in FM or AM, or while transmitting from another receiver. It is also silent while any of the radio's own voice stages (TX proc) runs, and for a moment after one stops, because their gain would read as a loss.
- **The Mic Level slider works as it does on a Flex with a PC microphone.** It is a 0–100 % level for your computer microphone, applied after the AetherTX chain. At 100 % it passes the full microphone level. The ALC only ever reduces. If your voice is still too quiet at 100 %, raise the microphone's input level in your operating system's sound settings. The level is remembered per radio. The Phone panel shows the **ALC Gain** the radio reports.
- **Microphone input on an HL2+ (AK4951).** With **Codec:** set to **AK4951 — HL2+ companion board**, the microphone source list in the P/CW panel offers **PC** and **MIC**. **MIC** transmits from the companion board's own microphone jack; **PC** is your computer microphone, as before. Each connection starts on **PC**. The Mic Level slider sets the **MIC** level the same way (0–100 %, 100 % passes the full level), and the Level gauge shows the radio's microphone peak while you transmit. **MIC** audio does not pass through AetherTX (RN2, its EQ and compressor, the test tone, the QSO recorder); the radio's own voice stages under [TX proc](#tx-proc-the-radios-voice-stages) process it when they are on. TCI audio, the WSPR beacon, the voice keyer, AX.25 packet and QSO playback still transmit as before, and **MIC** stays off for the whole of their transmission. **MIC** transmits only when you key with MOX, a PTT or a footswitch in a voice mode (USB, LSB, AM, FM and the like): a TCI or CAT PTT, TUNE, the tuner, and any key in a DIGU, DIGL or CW mode send no **MIC** audio. With **None** or **SquareSDR 2** selected, **PC** is the only source. If a microphone on **MIC** is too quiet even at Mic Level 100 %, switch on **Mic +20 dB Boost** under **Settings → Radio Setup... → Phone & CW**: the codec raises its digital microphone input volume by about 20 dB. AetherSDR keeps the setting for this radio and sets it again on every connection. It affects **MIC** only, not **PC**, and is dimmed when **AK4951 — HL2+ companion board** is not selected.
- **The ALC gauge shows the audio peak after the ALC, before the modulator.** It sits at the ALC target, −0.45 dBFS, while the ALC is reducing. It is not the transmitted envelope, which can stand above it when the audio is limited or compressed.
- **Data:** WSJT-X and similar programs work over the [TCI Server](./tci-server.md). Their power slider changes RF output, and the speech ALC does not raise client audio. The Mic Level slider does not change their audio, nor the WSPR beacon (−3 dBFS by default) or AX.25 packet.
- **CW** is keyed with host-timed edges, with sidetone, at the same carrier level as TUNE. CW settings are restored after a restart.
- **CW text from a logger:** rigctld `send_morse` is keyed by AetherSDR when the transmit slice is in CW, at the CW speed and break-in setting in AetherSDR, without local sidetone. With break-in off, the logger must key PTT first, or the text is refused. TCI and FlexCAT CW text are not keyed. See [CAT Control](./cat-control.md).
- **A key or PTT on the radio's own jack** shows as transmit and mutes the receiver for as long as the radio reports it. In a voice mode AetherSDR then keys its own modulator the way MOX does, so your microphone audio is transmitted, and releases it when the radio's PTT is released. The same refusals as MOX apply (receive-only mode, transmit inhibit, no transmit slice), and in DIGU or DIGL it is refused with "You cannot transmit voice in DIGU/DIGL mode": digital programs key through the [TCI Server](./tci-server.md). An EP6 stream gap longer than 2 s releases the followed host key, including when the first recovery attempt succeeds. A PTT that is already held when AetherSDR connects, or when the stream recovers after a dropout, is shown as transmit but keys nothing; release it and press again. A receiver-count change also requires a released level on the new stream before a new press can key; a transmission already following the radio PTT keeps its key until release. Delayed packets from the old stream can delay PTT changes for about 0.17 s at 48 kHz with one receiver; if the held PTT shows transmit without microphone audio after recovery, release it and press again. If you were already transmitting with MOX, TCI or TUNE, that transmission keeps its own release. If it ends while the radio PTT is still held, the radio stays in transmit without microphone audio until you release the PTT and press again. In CW the radio's own keyer drives it, and AetherSDR does not key.
- **TUNE** keys at **Tune Power**, and moving Tune Power during a tune changes the carrier. Tune Power is remembered per band.
- **Session safety:** MOX, CW PTT and TUNE requests are refused while the radio session is stopped. Stopping the session clears a held software key; reconnecting requires a fresh transmit request.
- **Show TX in Waterfall:** **Settings → Radio Setup... → Transmit → Show TX in Waterfall** lets the waterfall draw spectrum rows over the TX passband while transmitting. It starts off, and AetherSDR remembers your choice separately for each HL2 across reconnects and restarts. The control does not key the radio.
- **Max Power:** **Settings → Radio Setup... → Transmit → Max Power** shows the HL2's rated watts, read-only. The power gauge uses a 5 W scale, and forward power reads near PEP on speech.
- **SWR while transmitting** is the ratio of the highest forward and the highest reflected reading in each 0.1 s telemetry window, so it reads the load rather than the speech envelope. It appears about 0.2 s after keying and holds its last reading through short pauses in speech; when the carrier drops to a lower level and stays there, it also holds for a moment before following. This applies to overs AetherSDR keys (MOX, PTT from a client, tune); an over keyed on the radio's own PTT input still shows the latest pair. Unkeyed, and in **Tools → Radio Health...**, SWR is the ratio of the latest pair of readings.
- In the certification meter inventory, **NOT DELIVERED** means a keyed window cleared the SWR gate during this run and the meter received no keyed reading. A missing reflected sample can cause this. A link drop makes the result **INCONCLUSIVE**. Start a fresh run after the link recovers.
- **RF power slider:** the radio has 16 drive steps, so several slider positions do nothing and then one position adds about 1.25 dB.
- **AM, DSB and FM** transmit through the same TXA modulator as SSB. FM is simplex and carries no CTCSS tone.
- **DSB carrier:** DSB suppresses the carrier. On one HL2 into a dummy load, on a build of main from 2026-10-31 (`adc4e4a9f`), the remaining carrier measured 47 dB below the sidebands.
- **FM deviation** is set to 5 kHz, and no control changes it. Pre-emphasis raises the deviation with audio frequency and the ALC limits the input, so a steady tone stays under 5 kHz: a full-scale 1 kHz tone deviates about 1.4 kHz, and a 2 kHz tone at −6 dBFS about 1.7 kHz. Audio above the TX high cut is filtered out. Speech deviation has not been measured.
- **Modes that refuse to transmit:** SAM, WBFM and DRM refuse MOX and TUNE. SAM is a receive detector choice; wide FM has no transmit modulator, and DRM has no encoder. A mode the HL2 cannot demodulate is refused everywhere.
- **TX drive and LNA gain** are remembered per band.
- **TX output, ANT or RF1:** the slice's TX antenna button chooses where transmit leaves the board. **ANT**, the default, uses the onboard PA. **RF1** is the low-power output with the PA off. The choice is remembered per radio and comes back on the next connect; RF1's drive starts at 0 % each time. The choice cannot change while the radio transmits.
- **RF power on RF1** is a separate setting. It starts at 0 % each time you select RF1 and is not remembered per band; your ANT drive for each band is kept and returns when you select ANT. TUNE on RF1 runs at the RF1 setting, and Tune Power has no effect there.
- **On RF1 the TX applet's power and SWR gauges are dimmed and say "not measured on RF1".** The HL2 has no power detector on RF1, so they cannot show what RF1 sends; a reading near 0 is expected, not a fault. Screen readers announce the same reason. An amplifier keyed from EXTTR still keys on RF1, the IO board still receives the TX frequency, and the gateware tuner request is not raised. A CAT program's antenna command (`set_ant`) changes only the receive antenna, and recalling a band-stack entry leaves the TX output where it is.
- **MON** and its volume slider, and **VOX** and its level slider, are disabled because these controls are unavailable on the HL2. Their tooltips and accessible descriptions explain why.

> **Upgrading from an older version:** CW keys at the same carrier level as TUNE, about 6 dB (four times the power) above earlier versions at the same RF power setting. Check your RF power before you key CW into an amplifier or a low-power load.

> **Upgrading from an older version:** the transmit queue adds about 43 ms of audio delay and can discard about 43 ms more audio when you release PTT. The shorter voice filter partly offsets the start delay: one HL2 tone measurement showed about 12 ms more leading silence overall. Allow the audio to finish before releasing PTT; external digital-mode timing must accommodate the queue delay.

## TX proc: the radio's voice stages

The HL2's modulator has voice stages of its own. The **TX proc** applet appears in the applet panel when an HL2 is connected. Every stage is off until you switch it on, so an HL2 transmits as before until you do.

The rows are in the order the radio runs them:

- **ROT** (phase rotator), with **Corner** (50 to 2000 Hz) and **Stages** (1 to 16). It runs first.
- **EQ** switches the radio's EQ on. It uses the **TX** bands of the [EQ applet](./tx-controls.md#using-the-eq-applet); there is one set of bands. **Open EQ** opens that applet.
- **LVLR** (leveler), with **Max gain** (0 to 20 dB) and **Decay** (1 to 5000 ms). **Hang** is dimmed: the radio's leveler has none.
- **CFC** (continuous frequency compressor), with its curve shown read-only and in words, and **Pre-comp** (0 to 16 dB). The CFC adds about 75 ms of delay (calculated): it works on a 4096-sample window at 48 kHz.
- **COMP** (compressor), with **Level** (0 to 20 dB).
- **CESSB** (controlled-envelope SSB) runs only with **COMP**. It holds down the peaks the compressor's clipping leaves, so the same peak power carries more average power. Measured offline through the HL2's modulator with COMP at 5 dB, it lowered the peak-to-average ratio by 0.8 dB on recorded speech and 1.1 dB on a test signal, and raised talk power by the same amounts, compared with COMP alone. It put less energy outside the passband than COMP alone, not more. Switching it on or off takes effect from the next over, like the other stages.

A gauge for the radio's EQ, leveler and CFC appears beside its row while that stage is on. It shows a reading only while you transmit. The compressor's reading is the P/CW applet's **Compression** gauge.

**Who runs each function.** One stage runs each function, never two. Each row ends with a word: **Radio**, **AetherTX** or **Off**. If the same function is on in AetherTX, AetherTX runs it for your microphone and the radio's stage stays off for that audio. The AetherTX twins are: **EQ** for EQ, the **Compressor**'s phase rotation for ROT, **CFC** for CFC, **LVLR** for LVLR, and both the **Compressor** and **Peak control** for COMP. Peak control is a clipper, so it also stands in for CESSB, and the radio never clips your voice a second time behind it. TCI voice joins after AetherTX, so the radio's stage still processes it; the word then reads, for example, **AetherTX · TCI Radio**. The radio's stages run only in LSB, USB, DSB, AM and FM, never in DIGU, DIGL or CW. TCI audio in USB counts as voice: digital modes sent over TCI (FT8 from WSJT-X, for example) get the radio's stages unless the rig is in DIGU or DIGL. The voice keyer and QSO playback never get them.

The same answer shows in three other places:

- The P/CW applet shows a **Source** line under **PROC**: **Radio** or **AetherTX**, with a line that says why when AetherTX runs it or when no compressor is on. **PROC** still switches AetherTX's compressor.
- The EQ applet shows **Transmit EQ: Radio**, **AetherTX** or **Off**.
- In the AetherTX window, a stage the radio runs stays in its place with a second line, **In use by the radio**, and the reason above its page. Tick its box to hand the function to AetherTX from the next over.

**When a change takes effect.** While you transmit, nothing in TX proc can be changed: the controls are dimmed and the line under them reads "On the air. Unkey to change." Unkeyed, a change is stored at once and applies from your next over. EQ bands you move while transmitting are written when you unkey. Within one transmission no radio stage starts and none gets stronger, also when another source joins it (TCI voice during a microphone over); that waits for the next transmission.

**Handing a function over.** A function moves between the radio and AetherTX only between overs. Switch on in AetherTX, while you transmit, a stage whose function the radio runs, and AetherTX skips it until you unkey; from your next over AetherTX runs it and the radio's stage stays off. Switch it off while you transmit, and the radio's stage starts from your next over. So no radio stage is switched off under your voice, and no AetherTX stage starts in the middle of an over with its buffer empty. On a radio without these stages (any FLEX), AetherTX's stages switch at once, as always.

**When a stage stops during an over.** A radio stage stops mid-over only when the audio stops being voice: you switch to a mode without voice stages, or engine audio (a beacon, a tune tone) replaces your voice. The radio's stage then leaves the audio at once: EQ and rotator stop, the compressor passes the audio through unchanged (no gain, no clipping), CESSB stops with it, and the leveler and CFC fade out over about 43 ms. Its gauge stops at once; the **Compression** gauge then reads 0 while the radio holds the function to the end of the over.

**Where it is stored.** Under **Settings** the applet shows which HL2 the settings belong to. They are stored for that radio only; another HL2 keeps its own, and nothing is copied between radios. Connecting, reconnecting or switching radios never changes a radio's stored settings: the radio's EQ bands are written only when you move a **TX** band in the EQ applet, or switch **EQ** on, with that radio connected.

All HL2 builds use WDSP’s TXA modulator for transmit.

## PureSignal

PureSignal corrects the transmitter's distortion with adaptive pre-distortion. The HL2 measures its own transmitted signal on a feedback receiver. The **PS** applet appears in the applet panel when an HL2 is connected.

**What it needs.** PureSignal uses DDC 2 and 3 for the feedback and the transmit reference, so it needs:

- gateware that offers four receivers;
- a span narrow enough for four receivers to fit the link;
- at most two receivers open. While PureSignal is on, you cannot open a third.

When one of these is missing, the PureSignal button is dimmed, and the line under it says why.

**Controls.** Hover over any control in the applet for a short explanation.

- **PureSignal** turns it on and off. You can turn it on or off only while you are not transmitting. If you left it on, it comes back on when you connect again, including when the link recovers from a watchdog interruption. If the HL2 cannot run it at that moment, for example because three receivers are open, it stays off and the line under the button says why. Its remembered preference stays on; to change it, first restore a configuration where PureSignal is available.
- **Auto** calibrates again and again while you transmit. Unticking **Auto** stops new calibrations and keeps the last good correction, until you press **Reset** or turn PureSignal off.
- **Single** calibrates once, on your next transmission, then holds that correction. It stays lit from the press until that calibration is done. If the calibration fails, Single starts it again, three tries in all, and then turns off.
- **FB** is the feedback level. A calibration needs it inside the marked window (128–181).
- The line under the meter shows the attenuation, the number of calibrations and the engine state. The state line says what PureSignal is doing, for example "Armed — key into a load to calibrate".

PureSignal never keys the radio. It calibrates on transmissions you make yourself: key into your antenna or a dummy load.

**Settings** (under **▸ Settings**):

- **Auto-attenuate feedback** moves the receive attenuation while keyed, so the feedback level stays in the window. Turn it off to set **TX att** by hand (−28 to 31 dB).
- If the attenuation reaches its maximum (31 dB) and the feedback is still above the window, the state line says "Feedback too strong to calibrate at 31 dB". PureSignal cannot calibrate until the level comes down. This happens with an external amplifier's RF sampler at high power. Put a fixed attenuator (for example an SMA attenuator) in the feedback line until the level settles inside the window.
- If the HL2 itself reports ADC overload while you transmit with PureSignal on, the state line turns red: "WARNING: ADC overload while transmitting — the feedback overdrives the receive input". The feedback is then too strong for the receive converter, and no calibration done at that level can be trusted. Add the attenuator before you transmit at that power again. The warning stays after you unkey. It clears when the radio reports a clean measurement window during a transmission or when you turn PureSignal off. At the other end, "Feedback too weak at full gain" means the coupler or sampler gives too little signal.
- **Reset** drops the correction.
- **Save…** writes the current correction to a file. **Restore…** loads one. The file path must be shorter than 256 bytes. WDSP file errors appear in the state line, taking priority over the ready indication. WDSP latches these errors until its transmit channel is rebuilt.

**Single, Reset and Restore switch Auto off,** because each one replaces continuous calibration with a correction you chose. Press **Auto** again to go back to continuous calibration.

AetherSDR remembers **PureSignal** on or off, **Auto**, **Auto-attenuate feedback** and a manual **TX att** for each HL2. A mode or filter change that rebuilds the transmit channel also clears a held Single or restored correction; calibrate again or restore it. A correction is not remembered: after a restart, PureSignal calibrates again, or you load one with **Restore…**. The attenuation that auto-attenuate reaches is not remembered: each session finds it again on the first calibration.

## Other Features

- CW, RTTY and AetherClock decoders, and the QSO recorder.
- AX.25 packet with AetherModem (APRS, KISS TNC, terminal and mailbox).
- **Memory channels**, stored on this computer in the bank shared by radios without memory slots. See [Memory Channels](./memory-channels.md).
- **Tools → Radio Health...** shows link, temperature, PA current (in amps, and the raw count), gateware, the TX output and the transmit voice chain.
- Connection health in the title bar, status bar and network statistics.

## Reference

### Not available on the HL2

- DAX, SmartLink or Multi-Flex.
- The status-bar **CWX**, **DVK** and **FDX** toggles are hidden: the HL2 has no radio-side CW text keyer, voice keyer or full duplex. rigctld CW text is keyed by AetherSDR instead.
- FM repeater duplex and CTCSS encode.
- Line out and headphone controls: the **Line Out:** and **Headphone:** rows under **Settings → Radio Setup... → Audio → Radio Audio Outputs** are dimmed. A codec board's speaker level is under **HL2 Hardware**.
- Transmit timings. The fields under **Settings → Radio Setup... → Transmit → Timings (in ms)** are dimmed: "Unavailable: this radio does not accept transmit timings from here. No delay or timeout set here is applied." The transmit time-out that applies is **Transmit time-out (this computer)** on the same page; see [Transmit time-out](./tx-controls.md#transmit-time-out).
- Controls the HL2 cannot honor are dimmed with their reason, or refuse with a notice.

## Known issues

- RF1's output level against the RF power slider, and its harmonics, have not been measured ([#7257](https://github.com/aethersdr/AetherSDR/issues/7257)). Start low and use a fixed attenuator before any receiver or analyzer.
- Each over starts with keyed silence before your audio is transmitted: about 125 ms from the microphone and 175 to 195 ms from a TCI client, longer when the client's audio arrives unevenly ([#6052](https://github.com/aethersdr/AetherSDR/issues/6052)).
- With no audio input device on the computer, a voice transmit still keys the HL2 but sends no RF. The AetherTX notice says so, and the first voice transmission in that state also shows the notice on the panadapter; CW, TUNE and TCI audio are not affected. See [Aetherial Audio](./aetherial-audio.md#requirements) ([#7078](https://github.com/aethersdr/AetherSDR/issues/7078)).
- A CW key on the HL2's own key jack gives no sidetone on the computer: the radio makes the CW itself, the receiver is muted while it does, and the client sidetone follows only AetherSDR's own keyer ([#5909](https://github.com/aethersdr/AetherSDR/issues/5909)). An HL2+ with the AK4951 selected plays its own sidetone instead; see **Local Audio** above.
- On an HL2+ (AK4951), CW keyed by AetherSDR (a paddle on the computer, CW text, or a TCI or CAT keyer) has no sidetone on the radio's headphone output ([#7651](https://github.com/aethersdr/AetherSDR/issues/7651)).
- On an HL2+ (AK4951), AetherSDR sets the radio keyer's CW PTT delay to 0 and its hang time to the CW **Delay:** (1023 ms at most), replacing values another program may have set since the radio was powered on. A changed setting is sent only after the radio reports its keyer idle, so a change to **Speed:**, sidetone level, pitch or **Delay:** made while the radio is transmitting or within its hang time applies once the radio has dropped out of transmit. A key-down in the few milliseconds before that write reaches the radio can still hold the radio in transmit for about 5.5 s with no carrier before the first element goes out: the radio's keyer ends a delay only on an exact count, and a delay shortened under a running count waits for its counter to wrap. A shorter **Delay:** strands the hang the same way only if it reaches the radio more than one element, one space and the new hang time after that idle report; the radio then stays in transmit with no carrier for about 5.5 s after the last element. The keyer speed from the CW sidebar is sent the same way. A dot at the 60 WPM cap lasts 20 ms, so a speed change can only strand an element if it reaches the radio more than about 20 ms after that idle report; then a dah can stay keyed, with carrier, for about 5.5 s.
- Paddle CW from AetherSDR's keyer goes on the air at least the **Edge lead:** after the sidetone (**HL2 Hardware → CW Timing**, 40 ms unless you change it), so that a busy computer does not change dit and dah lengths. If the app stalls for longer than that, the rest of that transmission goes out later by the stall, with the same element lengths, and the gap before it is that much longer. A stall of more than a quarter second beyond the edge lead stops the carrier until the transmission ends, and the panadapter shows a "TX failed" notice reading "CW keying fell too far behind" once for that transmission ([#5065](https://github.com/aethersdr/AetherSDR/issues/5065)).
- The HL2+ (AK4951) **MIC** input has not yet been tested on the air or with a companion board. **Mic +20 dB Boost** has not been measured on a companion board either.
- One user reports a row of evenly spaced peaks on the 10 m panadapter while transmitting FT8 at 28.074 MHz. It is not confirmed: a receive-only check of 10 m on another HL2 found none on a dummy load ([#6577](https://github.com/aethersdr/AetherSDR/issues/6577)).
- One user reports that a transmission keyed over TCI on v26.11.2 drops out every few seconds. It is not reproduced: in 31 TCI overs into a dummy load on another HL2, on v26.11.2 and on main of 2026-11-12 (`50ed5fff2`), transmit and audio held for the whole over ([#7188](https://github.com/aethersdr/AetherSDR/issues/7188)).

### What has not been tested

This page was checked with one Hermes-Lite 2 (gateware 74) at one station. `radiocert` `tune`, `rx`, `tx`, `meters`, `persist` and `all` ran on macOS and on Linux; on Linux without a desktop and with null audio devices. Reports from other setups are welcome ([#5678](https://github.com/aethersdr/AetherSDR/issues/5678)).

Field time continues after the Supported label: at least 20 hours on the air with a released build, from at least two stations (one of them not ON8ST's), over at least two weeks, with no open bug against the supported HL2 in that time. Each station posts its hours, modes, OS, version, gateware and board on [#5678](https://github.com/aethersdr/AetherSDR/issues/5678).

Not yet tested:

- Windows: not yet certified. That waits for a Windows `radiocert` run posted on [#5678](https://github.com/aethersdr/AetherSDR/issues/5678). Boards built on the HL2 are not tested either.
- Transmitting into an antenna: every transmit test went into a dummy load.
- Calibrated power: the forward power and SWR readings are not checked against a calibrated meter, so they are not calibrated watts.
- Transmit linearity: intermodulation (IMD) has not been measured with a calibrated instrument.
- CW sent with a key on the radio's own jack.
- What the radio does when AetherSDR disconnects, hangs or crashes while transmitting. Refusing to transmit while the session is stopped is checked by automated tests only, not on a radio.
- Receive audio in each mode, end to end on a radio. AGC, a manual notch, squelch, NR and ANF are checked by automated tests without a radio, in USB only (NR and ANF also in CW for the mode rule).
- Receive on 10 m free of spurs from the radio itself.
- A change made from a CAT or TCI program reaching both the on-screen control and the radio.
- Modes, filters and bands coming back after a restart are checked by automated tests without a radio; saved filter presets are not covered.
- Two HL2s used from one computer.
- aetherd, the headless server: only connecting and receive controls have been checked, with one HL2. Its AGC threshold, noise blanker, noise reduction, RIT and RF gain controls are checked by automated tests only. aetherd does not transmit with an HL2.

## Troubleshooting

### The first connect takes a long time

On a computer's first connect, AetherSDR plans the HL2's DSP filters.

1. Wait for it to finish; the app stays responsive meanwhile.
2. Later connects reuse the saved result and are quick.

### The HL2 is not in the radio list

The discovery probe got no answer, or could not use a network interface on this computer.

1. Open **Help → Support & Diagnostics...** and look in the log for lines starting `HL2 discovery:`. `cannot bind` or `no usable IPv4 interface` means a network interface on this computer could not be used; `no Hermes-Lite 2 answered 3 sweeps` means the probes went out and no HL2 replied.
2. If the HL2 is on another subnet or across a VPN, use **Connect by IP** instead (see [Manual Connection](./manual-connection.md)).

### Span buttons are dimmed on a panadapter

The receivers share one sample rate, and only one pane controls it.

1. Change the span from the pane that holds the TX slice (or, if none does, the first docked pane).
2. If the span will not go above 96 kHz, untick **Use low bandwidth mode** in the Connect to Radio window and reconnect.

### Data-mode audio is too quiet

**DIGU** and **DIGL** turn AGC off on that receiver, so the fixed AGC-off gain sets the level.

1. Raise the **AGC-T** slider on that receiver (4–64 dB, 10 dB by default).

### MOX or TUNE is refused

SAM is receive-only. WBFM has no transmit modulator, and DRM has no encoder, so those modes also refuse to transmit.

1. Switch the slice to USB, LSB, AM, DSB, FM, CW or a data mode before keying.

### The Calibration controls are disabled

**External 10 MHz reference at CL1** is on, which zeroes and disables the manual calibration.

1. Open **Settings → Radio Setup... → HL2 Hardware**.
2. Untick **External 10 MHz reference at CL1** if you want to calibrate the crystal instead.

### Moving the RF power slider changes nothing

The HL2 has 16 drive steps, so several slider positions fall on the same step.

1. Keep moving the slider; the next step adds about 1.25 dB.

## See also

- [Supported Radios](./supported-radios.md)
- [Manual Connection](./manual-connection.md)
- [Low Bandwidth Connections](./low-bandwidth-connections.md)
- [Before You Transmit](./before-you-transmit.md)
