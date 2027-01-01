---
title: "DAX IQ Streaming"
slug: "/dax-iq-streaming"
description: "DAX IQ delivers raw I/Q samples from the radio's digital down-converter to other SDR programs."
status: "Supported"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio

:::

DAX IQ delivers raw I/Q samples from the radio's digital down-converter to other SDR programs. Regular [DAX Virtual Audio](./dax-virtual-audio.md) carries demodulated audio from a slice; DAX IQ carries the unprocessed complex signal of a **panadapter**, before any mode, filter or AGC. AetherSDR offers **four IQ channels** at 24, 48, 96 or 192 kHz, depending on the radio model. DAX IQ is a FlexRadio feature.

Typical uses:

- **Second-opinion SDR software:** run SDR#, GQRX, SDR Console or similar alongside AetherSDR.
- **Skimmers:** CW Skimmer and SDC take IQ through the [TCI Server](./tci-server.md), up to four streams at once.
- **Recording and analysis:** record raw IQ with the [IQ Recorder](#recording-iq-to-a-file), or feed GNU Radio or your own DSP.
- **Satellite data:** the built-in WFM demodulator (below).

## Setup

### Choosing which panadapter feeds a channel

IQ channels belong to panadapters, not slices. In the panadapter overlay, open the **DAX** flyout and pick the channel in **IQ Ch** (None, 1–4). The stream itself is switched on in the DAX IQ applet.

### Starting a stream

1. Open the **DAX IQ** applet (applet-tray button **IQ**, closed by default).
2. Choose a rate for the channel.
3. Press **On** for that channel.

The button follows the radio's stream status, not just acceptance of the request.
Turning a channel off cancels an unanswered create. A quick **On → Off → On**
waits for the old allocation to settle before requesting its replacement.

## Using DAX IQ

### Getting IQ into other programs

On **Linux**, each running channel appears as a virtual capture device named **AetherSDR DAX IQ n** (PulseAudio/PipeWire source `aethersdr-iq-n`): float32 stereo, I on the left channel and Q on the right, at the rate you chose.

- **SDR#:** pick the audio IQ input, choose **AetherSDR DAX IQ 1**, and set the same sample rate.
- **GQRX:** use a PulseAudio I/Q input on **AetherSDR DAX IQ 1** at the matching rate.
- **GNU Radio:** an Audio Source on `aethersdr-iq-1` at the matching rate gives interleaved I/Q.

On other platforms, take IQ through the [TCI Server](./tci-server.md) instead, which is how CW Skimmer and SDC connect.

### Recording IQ to a file

The **IQ Recorder** applet (applet-tray button **IQREC**, closed by default) writes one running IQ channel to disk, exactly as the radio sends it.

1. Turn the channel on: set **IQ Ch** for the panadapter and press **On** in the DAX IQ applet, as in [Setup](#setup). A channel that another program has turned on through AetherSDR works too.
2. Choose the channel in the IQ Recorder.
3. Press **Record**. The button changes to **Stop**, and the length and size of the recording run along below it.
4. Press **Stop**.

The recorder never turns a channel on or off. While no channel is running, **Record** is dimmed and the applet says why.

Each recording is a pair of files in the [SigMF](https://sigmf.org) format, which other SDR tools can open:

- `aethersdr-iq-<center in Hz>-<UTC date and time>Z.sigmf-data`: the samples.
- The same name with `.sigmf-meta`: the sample rate, the radio's model and the time, plus every retune of the panadapter, every transmission and every gap.

With a slice on the panadapter, the `.sigmf-meta` file also holds that slice's average S-meter level, so a player can show the recording at its real strength. Leave the slice's frequency and filter and the panadapter's RF gain alone while you record, or this level is left out.

The samples run to about ±32768, not ±1, so a program that expects ±1 shows them about 90 dB too strong.

Keep the two files together. They hold no callsign, serial number or station name. To change the folder, press **Settings** in the applet, then **Change...**.

**Gaps.** If the network or a slow disk loses samples, the applet shows how many gaps there were and how much time they cover. The recording marks each one, so nothing after it shifts in time.

**A recording ends by itself** when the channel is turned off, changes its rate or moves to another panadapter, when the radio disconnects, when no IQ arrives for 60 seconds, when the disk refuses the data, or when less than 512 MB is free on it. The applet says which. Everything recorded up to then is kept.

Recordings grow quickly:

| Rate | Per minute | Per hour |
|---|---|---|
| 24 kHz | 12 MB | 0.7 GB |
| 48 kHz | 23 MB | 1.4 GB |
| 96 kHz | 46 MB | 2.8 GB |
| 192 kHz | 92 MB | 5.5 GB |

### WFM demodulator (satellite data)

AetherSDR can FM-demodulate a panadapter's DAX IQ stream on the computer, for G3RUH 9600-baud satellite data. The chain applies phase-continuous Doppler correction, resamples to exactly 48 kHz and uses a flat discriminator, then sends the audio to a virtual audio cable for a program such as HS-SoundModem.

1. In the panadapter overlay **DAX** flyout, set **IQ Ch** first.
2. Press **WFM**, directly below it. It works in any slice mode, on the flyout's slice.
3. The first time, a **Select WFM Audio Output Device** dialog asks for the output. Choose a virtual cable (for example Hi-Fi Cable, BlackHole or a PipeWire null sink) and optionally remember the choice.

The output must take 48 kHz Float audio. On a mono-only output, except on macOS, WFM sends mono. If the output refuses 48 kHz Float, WFM does not start: the button releases, the remembered output is cleared so the dialog asks again, and the log names the output and the format it refused.

WFM needs a radio with DAX IQ; on other radios it is refused with a notice.
C-QUAM AM stereo (the **Stereo** button on the VFO flag) also uses channel 1, so WFM and AM stereo can't run together. See [AM stereo (C-QUAM)](./vfo-widget.md#am-stereo-c-quam).
WFM needs channel 1 to be free; it does not borrow a stream
already used by the DAX IQ applet or TCI. Stopping WFM releases only its original
IQ allocation, not a replacement stream created after a reconnect.

## Reference

### The DAX IQ applet

The applet has one row per channel, **IQ 1** to **IQ 4**:

<img src="/img/screens/dax-iq-applet.png" width="248" alt="DAX IQ applet. Four rows, IQ 1 to IQ 4, each with a sample-rate selector set to 48k, an empty level bar and an Off button." />

*The DAX IQ applet: four IQ channels, each with a sample rate and an on/off button.*

| Control | What it does |
|---|---|
| Rate | 24k, 48k, 96k or 192k; unsupported rates remain visible and disabled, with a reason |
| **Off / On** | Creates or removes the IQ stream for that channel |
| Level meter | Signal level in dBFS over a −70 to −10 dBFS window. Normal signals sit low; a full bar means you are near overload. |

The rate and on/off state of each channel are saved and restored at startup. A saved 192k selection uses 96k when connecting to a model limited to 96 kHz. This fallback does not overwrite the saved preference: it returns to 192k on a model that supports it, unless you choose another rate.

When you load a profile, existing IQ streams keep their current rate. AetherSDR applies the saved rate and the same model limits only when it needs to recreate a missing stream.

Higher rates use more of the radio's resources and more network bandwidth.

### Limits

- FLEX-6300, FLEX-6400/6400M, FLEX-8400/8400M and AU-510/510M support 24, 48 and 96 kHz.
- FLEX-6500, FLEX-6600/6600M, FLEX-6700/6700R, FLEX-8600/8600M, AU-520/520M, ML-9600/W/X, MLS-9601, CL-9300, CLS-9301 and RT-2122 also support 192 kHz.
- Until a supported model is identified, IQ rate selection and stream creation are unavailable. TCI rate requests follow the same model limits.
- The radio reports how many IQ channels it can supply; four is the maximum.
- Receivers on the same panadapter share that panadapter's IQ stream, so four independent band views need four panadapters.

## Troubleshooting

### A program sees no AetherSDR DAX IQ device

The device only exists on Linux, and only while that channel's stream is on.

1. In the panadapter overlay **DAX** flyout, set **IQ Ch** for the panadapter you want.
2. In the **DAX IQ** applet, press **On** for that channel.
3. On macOS or Windows, connect the program through the [TCI Server](./tci-server.md) instead.
4. Set the program's sample rate to the rate chosen in the applet.

### WFM is refused with a notice

The connected radio has no DAX IQ.

1. Use a FlexRadio, which supplies DAX IQ.

If the status bar says **WFM needs DAX IQ channel 1 to be free**, stop the
channel's existing applet or TCI consumer and wait for its removal before
starting WFM.

### A channel stays Off after a stream request times out

An unanswered allocation is not automatically retried: the radio may have
created it without returning a usable reply.

1. Check the connection and logs for the stream request's result.
2. Reconnect to clear the previous session's unconfirmed requests.
3. Enable the channel again once the radio is connected and identified.

### Record is dimmed in the IQ Recorder

The applet names the reason.

1. **No DAX IQ channel is on:** press **On** for a channel in the **DAX IQ** applet.
2. **DAX IQ channel *n* has no pan:** in the panadapter overlay **DAX** flyout, set **IQ Ch** to that channel.

## See also

- [DAX Virtual Audio](./dax-virtual-audio.md)
- [TCI Server](./tci-server.md)
