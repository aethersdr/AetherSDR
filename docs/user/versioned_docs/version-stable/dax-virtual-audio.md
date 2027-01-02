---
title: "DAX Virtual Audio"
slug: "/dax-virtual-audio"
description: "DAX (Digital Audio eXchange) creates virtual audio devices on your computer that digital-mode programs (WSJT-X, fldigi, JS8Call, VARA and others) use as their sound card."
status: "Supported"
applies_to: ["FlexRadio", "RTL-SDR (experimental, receive-only)"]
platforms: ["Linux", "macOS", "Windows"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio, RTL-SDR (experimental, receive-only) · **Platforms:** Linux, macOS, Windows (DAX TX stream selection only)

:::

DAX (Digital Audio eXchange) creates virtual audio devices on your computer that digital-mode programs (WSJT-X, fldigi, JS8Call, VARA and others) use as their sound card. Receive audio flows from a slice to the program, and the program's transmit audio flows back to the radio, all through AetherSDR with no cables.

FlexRadio provides receive and transmit DAX. AetherSDR hosts virtual audio devices on Linux and macOS; its DAX TX stream selection controls are also available on Windows. RTL-SDR provides experimental **receive-only** DAX on Linux and macOS; see [RTL-SDR receive audio](#rtl-sdr-receive-audio). On radios without an audio-export route, use the [TCI Server](./tci-server.md).

## Requirements

| Platform | DAX |
|---|---|
| **Linux** | Built in. Needs PipeWire. Receive channels are native PipeWire streams; they also show up through PipeWire's PulseAudio and JACK layers. |
| **macOS** | Built in, through the **DAX Virtual Audio Driver** that ships in the AetherSDR DMG; install it from there. If it is missing, enabling DAX shows "DAX Audio Driver Missing". |
| **Windows** | No built-in DAX driver. The DAX applet says "No built-in DAX driver on Windows. Use TCI, or SmartSDR DAX." The **DAX** control is **Unavailable**; the **TX stream** toggle selects AetherSDR's own stream independently of audio drivers. SmartSDR DAX manages its own separate stream. Use the [TCI Server](./tci-server.md) (audio and CAT over one connection), or FlexRadio's own SmartSDR DAX, for audio. |

## Setup

### Turning DAX on

- The **DAX Audio** applet (applet-tray button **DAX**) has a **DAX: Enabled / Disabled** button at the bottom. It starts or stops local virtual audio routing. It is **Unavailable** on Windows and in builds without local bridge support, with an explanation.
- **Settings → Autostart DAX with AetherSDR** is the same setting: while it is on, DAX starts every time you connect. This menu entry is not shown on Windows.

### Assigning a slice to a DAX channel

On FlexRadio, the radio sends a slice's audio to the DAX channel set on that slice. Choose it on the slice's **VFO widget → DAX tab** (**DAX Ch**). The channel list follows the radio's capacity, and a slice on a channel the radio cannot back shows **Off**.

The panadapter overlay's **DAX** flyout is for IQ instead: it holds **IQ Ch** and the **WFM** button (see [DAX IQ Streaming](./dax-iq-streaming.md)).

### Checking the devices (Linux)

```bash
pactl list sources short | grep aethersdr   # DAX 1..N capture devices
pactl list sinks short   | grep aethersdr   # TX device
```

Stale devices left by a crash are cleaned up the next time DAX starts.

## Using DAX

### RTL-SDR receive audio

Turn on **DAX Audio** and select the matching **AetherSDR DAX n** input in your program. Native receive export requires a build with WebSockets support. Input 1 follows TCI receiver 0, input 2 follows receiver 1, and so on; the applet displays the assigned slice. These assignments do not use the FlexRadio **DAX Ch** selector, and neither a running TCI listener nor a connected TCI client is required.

Speaker gain and mute do not alter exported audio. Receiver squelch still applies, and the DAX row has its own gain. Linux exports mono at 48 kHz; macOS exports stereo at 24 kHz through the installed DAX driver. Use stereo TCI when stereo WFM is required on Linux. RTL creates no TX endpoint and the TX control is unavailable.

The normal RTL limit remains one receiver. Additional inputs are for the process-only [multi-receiver evaluation](./rtl-sdr.md#multi-receiver-evaluation). An older four-input macOS driver must be updated separately before evaluating all eight inputs; building AetherSDR does not update an installed driver.

### Transmit audio

On FlexRadio, a digital program's audio from **AetherSDR TX** uses this client's DAX TX stream. Before transmitting, select your local TX slice and check that **TX stream** in **DAX Audio** reads **Selected** without **Audio blocked**. If it reads **Not selected** (for example, because another MultiFlex client's stream holds TX), click it while the radio is idle and wait for **Selected**. Put the TX slice in a digital mode (DIGU or DIGL) and initiate transmission separately in your program. Voice modes use your microphone.

With MultiFlex, another client can select its own DAX TX stream. AetherSDR's label follows the radio's report, and deselection blocks its DAX transmit audio. While the stream is deselected, a TCI key-up that carries audio is refused, with a notice on the panadapter saying the DAX TX stream is not selected. Click **Selected** while idle to deselect AetherSDR's stream. These actions do not change the TX slice or global DAX input, key the radio, start audio, or restore a previous transmission. A later transmission needs a new operator action.

After a transmission ends, the toggle becomes available when the radio reports
a settled receive state and local transmit preparation and cleanup have finished.

Selection requests are not saved or replayed on reconnect. The label follows current radio status and can already show **Selected** when the radio reports this client's stream as selected. If a request is refused or times out, the applet shows its reason; check the current status before making another request.

On Linux and macOS, starting the hosted DAX bridge temporarily selects **PC**
as the mic source. Stopping it restores the original source only in the same
radio session and only if you have not selected a mic source since it started.
This temporary selection is separate from DAX stream ownership and never keys
the transmitter.

### When AetherSDR creates its DAX TX stream

AetherSDR creates its DAX TX stream when something below asks for one. Until then, **TX stream** reads **Not selected** and there is no stream to select. On a FlexRadio, the stream is created by:

- **The TX stream toggle.** Clicking **Not selected** creates the stream if there is none and selects it. This does not key the radio.
- **A TCI key-up that carries audio.** The stream is created at the key-up, not when the program connects. The key-up waits for the radio to confirm the new stream, for up to three seconds.
- **The DAX bridge on Linux and macOS.** The stream is created when **DAX** is switched on, in any mode. The **Enabled** setting is remembered, so if DAX was left on, that is about three seconds after connecting. On Windows there is no built-in bridge, so this route does not apply.
- **A digital TX mode on Linux and macOS.** When the TX slice is in DIGU, DIGL, RTTY, DFM or NT, at connect or when it changes to one of them, the stream is created and `transmit dax` is turned on, whether or not DAX is enabled. That includes a mode change made by a TCI or CAT program. FM and NFM are voice modes: audio played into the DAX TX device is not sent there, even with **DAX** on. Use DFM for audio from software.
- **AetherSDR's own audio sources.** AetherModem (AX.25), the WSPR beacon, the voice keyer and TX Playback create it when they start a transmission. RADE digital voice (RAD2) doesn't use DAX.

Two things do not create it:

- **CAT keying.** A rigctld or SmartSDR-CAT key-up keys the radio without AetherSDR's stream. That is how a program using SmartSDR DAX transmits.
- **The mic source.** The **MIC**/**PC** selection decides where voice audio comes from. It does not decide whether the DAX TX stream is created, and both streams can exist together.

When the stream exists but reads **Not selected**, AetherSDR does not select it for you; [Transmit audio](#transmit-audio) above describes what is refused while it is deselected. The built-in WSPR beacon is the exception: it selects the stream for its frame and hands it back afterwards.

To see which step is missing when audio is sent and no power comes out, read `txChain` in the automation bridge's `get daxtx`, or `tx_chain` in the report from **Help → Slice Troubleshooting…**. It names the first missing stage: no stream, not selected (and which client holds it), the radio's DAX source off while transmitting, the radio in receive, or the most recent audio not being sent, with the reason. If a DAX source change is pending, the report shows the last value received from the radio. WSPR requires the radio's DAX source. In a multi-client session, traffic from another TCI client leaves the transmitting client's last fault visible.

On Linux and macOS, `dax_tx_mode_off` means the bridge received audio while the engine's DAX TX mode was off, or the mode switched off before the engine handled it. Check `audio_devices.dax_tx_mode` in the report. TCI restores the previous mode unless another change has taken precedence. A `rade_active` count means a [RAD2](./rade-digital-voice.md) slice was the TX slice, so audio played into the DAX TX device was not sent. It does not affect the verdict. A `tci_active` count means a TCI client was sending transmit audio for the current transmission, so audio played into the DAX TX device was not sent. It is sent again about 200 ms after the TCI client's audio stops. The TCI client's audio determines the verdict. The counters include earlier transmissions and receive time, while the verdict covers only the current transmission.

### Wiring WSJT-X (Linux and macOS)

This transmit-capable setup applies to FlexRadio.

1. Put the slice in **DIGU** and set its DAX channel to **1**.
2. Enable **DAX**, and check that **TX stream** reads **Selected** without **Audio blocked**. If it reads **Not selected**, click it while the radio is idle. Turn on a **Rigctld** CAT port (see [CAT Control](./cat-control.md)).
3. In WSJT-X, **File → Settings → Audio**: Input **AetherSDR DAX 1**, Output **AetherSDR TX**.
4. **Settings → Radio**: Rig `Hamlib NET rigctl`, Network Server `127.0.0.1:4532`, PTT Method `CAT`.

Full walk-through: [WSJT-X Integration](./wsjt-x-integration.md).

### Other programs

| Program | Modes | Audio in | Audio out | Rig control |
|---|---|---|---|---|
| **WSJT-X / JTDX** | FT8, FT4, JT65, Q65, WSPR | AetherSDR DAX n | AetherSDR TX | Rigctld CAT port, or TCI |
| **fldigi** | PSK, RTTY, MFSK, CW, … | AetherSDR DAX n | AetherSDR TX | Rigctld CAT port |
| **JS8Call** | JS8 | AetherSDR DAX n | AetherSDR TX | Rigctld CAT port |
| **VARA HF/FM** | VARA | AetherSDR DAX n | AetherSDR TX | Rigctld CAT port |
| **Dire Wolf** | APRS, packet | AetherSDR DAX n | AetherSDR TX | — |

For packet and APRS you may not need an external modem at all: see [AetherModem Packet Radio](./aethermodem-packet-radio.md).

### Two programs on two slices

Give each program its own DAX channel and its own CAT port (with a different **VFO A** slice).

## Reference

### Devices

For FlexRadio, AetherSDR offers **up to eight RX channels plus one TX channel**. The number of RX channels follows the connected radio's slice capacity (for example 8 on a FLEX-6700, 4 on a FLEX-6600 or 8600, 2 on a FLEX-6300 or 6400). Rows and devices above that number are not shown.

| Device | Direction | Purpose |
|---|---|---|
| **AetherSDR DAX 1** … **DAX 8** | Capture (input) | Receive audio from whichever slice is assigned that DAX channel |
| **AetherSDR TX** | Playback (output) | Transmit audio to the radio |

### The DAX Audio applet

Each RX row shows **DAX n:**, the slice currently assigned to that channel (or "—"), and a combined **level meter and gain slider**. The **TX:** row shows which slice holds transmit and the gain applied to audio coming from your program. Gains are saved per channel.

Each **RX** slider attenuates the audio on that channel's DAX device: **0%** mutes it, and **100%** is unity gain, the source level with no amplification. By default each channel starts at 50%, which is about 6 dB below the source level. If your program shows too little level, raise the slider toward 100%.

The RX meter shows the level after the slider on a logarithmic **-60 to 0 dBFS RMS** scale, the same scale as the [TCI Server applet's RX meters](./tci-server.md#receive-gain-and-level-metering). Half the bar is -30 dBFS RMS. The thumb shows gain, not audio level. The TX meter uses a different, linear scale, so do not compare it with the RX meters.

The **DAX** button starts or stops local virtual audio routing and controls **Settings → Autostart DAX with AetherSDR**. The **TX stream** toggle separately selects or deselects AetherSDR's transmit-audio stream. Receive audio can remain enabled while that stream is deselected; TCI and built-in audio sources can use the stream with the local bridge disabled.

The stream-selection row is present on every platform, including Windows:

| Control or status | Meaning |
|---|---|
| **TX stream: Not selected** | Click to select AetherSDR's stream. It can create that stream when needed. |
| **TX stream: Selected** | The radio confirms selection. Click while idle to deselect the stream. This does not start transmission. |
| **Selecting… / Deselecting…** | A request is pending. The toggle is disabled until the request settles. |
| **Unknown** | Current selection cannot be confirmed. The toggle is disabled while waiting for fresh radio status. |
| **Unavailable** | Disconnected or unsupported. The visible explanation, tooltip, and accessible description give the reason. |
| **Request refused / Request timed out** | The request failed; the displayed reason explains why. A timeout remains **Unknown** until fresh status arrives. |
| **Audio blocked** | Selection alone is insufficient for the current audio route. Do not treat a level on the TX meter as confirmation that audio reaches the radio. |

Manual handoff requires an idle radio with no local transmit intent or profile load in progress; selecting also requires a TX slice confirmed as belonging to this client. Selection is not saved or restored. The toggle does not start or stop the local bridge, change its autostart setting, change the TX slice or radio-wide DAX source, or key the transmitter.

On Windows, **DAX: Unavailable** describes AetherSDR's missing local virtual audio driver. TCI and built-in transmit sources can still use AetherSDR's **TX stream** toggle. FlexRadio's separate SmartSDR DAX application manages its own stream; this toggle does not control that application.

<img src="/img/screens/dax-applet.png" width="248" alt="DAX Audio applet. Receive level and gain bars for DAX 1, assigned to Slice A, and DAX 2 through DAX 8, unassigned. The TX row is assigned to Slice A. DAX is Enabled and the single TX stream toggle is Selected." />

*The DAX Audio applet with the local audio bridge enabled and AetherSDR’s TX stream selected.*

## Troubleshooting

### The program hears no audio

The slice has no DAX channel, or the program is reading a different device.

1. On FlexRadio, set a **DAX Ch** on the slice's **VFO widget → DAX tab**. On RTL-SDR, check the automatic slice assignment shown in the DAX applet.
2. In the program, choose the matching **AetherSDR DAX n** input.
3. On Linux, `pactl list source-outputs` shows which device each program is reading.

### Transmit audio does not reach the radio

The program sends to the wrong device, the TX slice is in a voice mode, or the wrong DAX TX stream is selected.

**With SmartSDR DAX on Windows:** set the program's audio output to SmartSDR DAX's TX device and key over CAT (rigctld or SmartSDR-CAT). CAT keys the radio without AetherSDR's **TX stream**, so leave that toggle **Not selected**. Selecting it takes DAX TX away from SmartSDR DAX, and the radio then transmits no power.

**With AetherSDR's own DAX:**

1. Set the program's audio output to **AetherSDR TX**.
2. Put the TX slice in a digital mode (DIGU or DIGL).
3. With the radio idle and your local TX slice selected, click the **TX stream** toggle. Wait for **Selected** without **Audio blocked**, then initiate a new transmission in your program.
4. If taking is disabled, read its tooltip for the current reason. Resolve an active transmission or profile load before requesting a handoff.

On a FlexRadio, **MOX** uses the selected DAX TX stream when DAX is on. With DAX off, it uses the configured mic input. On other radios, the DIGU/DIGL voice preflight still applies.

**If MOX works but the footswitch does not**, check [PTT Mic Override](./tx-controls.md#hardware-ptt-and-the-tx-source). On Flex firmware v4.3 and later, leave it off to send the selected DAX audio with a footswitch or mic PTT. With the override on, or on earlier firmware, hardware PTT selects the analog microphone.

On macOS and Linux, AetherSDR starts feeding **AetherSDR TX** only when the radio confirms that this station is transmitting from hardware PTT alone, with DAX and the local stream already selected. Anything playing into **AetherSDR TX** can go on air while you hold PTT.

Changing the PTT source, stream, TX slice, frequency, mode, TX antenna or XIT stops DAX audio even if the radio stays keyed. Starting tune, turning DAX off, loading a profile or moving to a transmit-inhibited pan also stops audio. Release PTT, verify the settings and key again.

### A DAX row is missing

The connected radio has fewer slices than that channel number, so AetherSDR does not show it. Use a lower channel number.

### WSJT-X shows "Error in Sound Input"

DAX was switched off while WSJT-X was using it.

1. Turn DAX back on.
2. Restart WSJT-X.

### There is no DAX on Windows

AetherSDR ships no DAX driver on Windows.

1. Use the [TCI Server](./tci-server.md), which carries audio and CAT over one connection, or FlexRadio's own SmartSDR DAX.

## See also

- [DAX IQ Streaming](./dax-iq-streaming.md)
- [CAT Control](./cat-control.md)
- [TCI Server](./tci-server.md)
- [WSJT-X Integration](./wsjt-x-integration.md)
- [AetherModem Packet Radio](./aethermodem-packet-radio.md)
