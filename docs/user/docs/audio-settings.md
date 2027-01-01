---
title: "Audio Settings"
slug: "/audio-settings"
description: "Audio settings control the radio's own audio outputs, the computer's speaker and microphone (PC Audio), SmartLink audio compression and QSO recording."
---

Audio settings control the radio's own audio outputs, the computer's speaker and microphone (PC Audio), SmartLink audio compression and QSO recording.

## Setup

Audio settings live on the **Audio** page of Radio Setup:

<img src="/img/screens/radio-setup-audio.png" width="960" alt="Radio Setup on the Audio page. Radio Audio Outputs has Line Out at 53 and Headphone at 100, each with a Mute button. Audio Compression (SmartLink / tailnet) has Auto, Uncompressed (selected) and Opus. Below are checkboxes to smooth packet loss and prevent system sleep, then PC Audio Devices with Input and Output both set to Built-in Audio Analog Stereo, a prompt-on-device-change checkbox, Audio Boost disabled and an audio buffer of 100 ms. The Recording group at the bottom has Record Mode Radio Side and Client Side (selected), a Save to path (blacked out) and Auto-record on TX." />

*Radio Setup, Audio page: the radio's audio outputs, audio compression, the PC audio devices and recording.*

- **Windows and Linux:** **Settings → Radio Setup... → RECEIVE & TRANSMIT → Audio**
- **macOS:** **AetherSDR → Preferences...**, then **Audio**

See [Radio Setup](./radio-setup.md).

## Choosing PC audio devices

### Input and Output

Choose the computer's microphone (**Input**) and speaker (**Output**) devices. The selection is saved and restored at startup, and you can switch devices while connected.

If the saved device is not connected, AetherSDR uses the system default device and keeps your saved choice. It switches back to the saved device when that device connects, without asking. On Linux, saved devices with IDs containing `.monitor`, `auto_null`, `echo-cancel`, or `combined`, or starting with `pulse_input_loopback`, are used again at the next launch rather than automatically restored when they reappear.

AetherSDR handles sample-rate conversion itself. The microphone is captured at whatever rate the device offers, processed at 48 kHz, and converted once to the radio's transport rate. The PC microphone is used for transmit when the radio's mic source is **PC** (see [Choosing the mic source](#choosing-the-mic-source)).

### Input Level

On macOS, **Input Level** shows the system's own input level of the chosen microphone, for example **28 % / 37 dB**. It is the level on the Sound page of the system settings; AetherSDR reads it and never changes it by itself. The line is not shown on Windows and Linux.

- **Open sound settings** opens the system's sound settings.
- **Raise input level...** shows the current level and the new one, and changes it only when you press **Raise**. The new level is 12 dB higher, up to the device's maximum; if the next transmission is still quiet, the notice offers another step. It is dimmed when there is no higher level to set, when the device has no input level in dB that can be set, and after a transmission in which the microphone was silent (a peak of -60 dBFS or lower). The change applies at once, also during a transmission, and to every program that uses the microphone. If the level changed while the question was open, nothing is set and the question is asked again with the new level; if the level cannot be read, nothing is set. If another microphone comes into use while the question is open, the question closes and nothing is set.

### When a device is plugged in or removed

When the operating system adds or removes an audio device, an **Audio Device Detected** dialog offers to switch PC audio to the new device or keep the current one, with a **Don't ask me again** option. It does not appear while your selected device is still available. In the dialog, leaving a direction on **System default** while its saved device is not connected uses the default for now and keeps the saved choice. Turn it on or off with **Prompt on Audio Device Changes** (on by default).

### When the PC microphone delivers no audio

On Windows, a microphone can open and then deliver nothing. AetherSDR checks 1.5 seconds after opening it and, if no audio has arrived, reopens it in the next audio format on its list, until audio arrives or every format has been tried. Trying them all takes up to about 25 seconds. If the microphone is still silent after that, or starts late and sounds dull, change **Mic source** away from **PC** and back to start again from the first format.

### When an output stops playing

If the output device stops taking audio, for example a Bluetooth headset whose link has failed, AetherSDR reopens it every few seconds and discards the audio it had queued for it each time, so memory stays bounded. Receive audio resumes with current audio once the output takes audio again, or at once when you choose another output. Stopping a WAV, QSO or monitor playback also stops it at once rather than playing out what is queued.

### Audio Boost

**Audio Boost** (Enabled / Disabled, off by default) applies a fixed software gain boost to PC speaker audio, for setups where AGC-controlled audio is quieter than you would like.

### Audio Buffer

**Audio Buffer** limits the backlog of received audio waiting for PC playback. The default is **100 ms**, adjustable from 50 to 1000 ms. The **Audio Health** page in **Tools → Network Diagnostics...** shows the buffer level live. See [Runtime Monitor](./runtime-monitor.md).

On Flex, PC Audio builds a cushion before starting or resuming after an interruption on LAN or SmartLink. This helps bridge uneven arrivals and adds listening delay. With the default setting, playback waits for 90 ms of audio. For lower latency on a clean connection, set **Audio Buffer** to **50 ms** to reduce the target to **40 ms**. The target stays 10 ms below the setting up to a maximum of 90 ms. Larger settings allow a bigger backlog without raising the target.

When the main RX or KiwiSDR backlog exceeds its limit, AetherSDR drops the oldest speaker-ready audio while keeping that source’s client DSP history continuous. Lowering the backlog limit also releases old queued audio when neural noise reduction is enabled. A long interruption can still cause an audible gap; raising the buffer allows more jitter at the cost of additional queued audio.

## Volume and mute

- **AF slider** (VFO flag or RX applet): the slice's audio level, 0–100.
- **Mute button:** single-click mutes or unmutes this slice; double-click mutes or unmutes all of your slices. **Radio Setup → Appearance & Behavior → Single-Click Delay** sets how long AetherSDR waits to tell a single click from a double click (0 makes single clicks instant and turns off the double-click action).
- Slice mute belongs to the radio, so it is not restored by AetherSDR on reconnect.
- **Title-bar speaker icon and master slider** always show the path you are actually hearing. With **PC Audio** on, they show and control the computer's mute and level. With PC Audio off, they show the radio's Line Out mute and level, including changes made by another Multi-Flex client.
- **Clicking the title-bar speaker** mutes or unmutes this computer's output and, on a radio with a line out AetherSDR can control, the radio's Line Out as well. On a radio with no such line out and PC Audio off, there is nothing to mute: the click is refused and the icon stays as it was.
- The volume keyboard shortcuts, FlexControl and HID controllers, and TCI `volume` all adjust the same level the master slider shows: the computer's level with PC Audio on, the radio's Line Out level with it off. MIDI **Master Volume** has its own rules; see [MIDI Controller Mapping](./midi-controller-mapping.md#using-midi-with-non-flex-radios).
- The title-bar headphone controls follow the radio's headphone output, and are dimmed on radios that have none.

## Recording QSOs

The **Recording** group controls QSO recording from the record and play buttons on the VFO flag and in AetherRX/AetherTX.

<img src="/img/screens/radio-setup-recording.png" width="643" alt="Recording group. Record Mode has Radio Side and Client Side buttons, with Client Side selected. The Save to field is blacked out, beside a browse button. Below are an Auto-record on TX checkbox and an Idle timeout of 120 sec." />

*The Recording group on the Audio page. The save path is blacked out.*

- Client-side recordings include the CW you send, so a QSO that switches between voice and CW stays in one file.
- Each recording is a 24 kHz or 48 kHz WAV, depending on the source, and never overwrites an existing file.
- Client-side recording needs PC Audio. With PC Audio off, AetherSDR refuses with "PC Audio Required for Client-Side Recording" rather than writing an empty file.
- On radios without a radio-side recorder, **Radio Side** is dimmed with the reason, and the record buttons record on this computer instead.

The settings are listed under [Recording settings](#recording-settings).

## Choosing the mic source

On a FlexRadio the microphone source is chosen in the P/CW applet. The sources are listed under [Mic sources](#mic-sources).

AetherTX (the client-side transmit processing chain) works only on audio from the computer, so it needs **PC** selected. If another source is selected, the Aetherial Audio applet says so and shows how to fix it. See [Aetherial Audio](./aetherial-audio.md).

## Reference

### Radio audio outputs

These control the physical audio outputs on the radio itself, for speakers or headphones plugged into the radio.

| Output | Control | Command |
|--------|---------|---------|
| **Line Out** | Gain slider (0–100) + Mute | `mixer lineout gain N` / `mixer lineout mute 0\|1` |
| **Headphone** | Gain slider (0–100) + Mute | `mixer headphone gain N` / `mixer headphone mute 0\|1` |
| **Front Speaker** | Mute only (models with a built-in speaker, the "M" models) | `mixer front_speaker mute 0\|1` |

On radios without one of these outputs, the matching controls are dimmed with the reason in the tooltip.

### Audio Compression (SmartLink)

Over SmartLink the radio's audio can be Opus-compressed to save bandwidth.

| Setting | LAN | SmartLink (WAN) |
|---------|-----|-----------------|
| **Uncompressed** (default) | Uncompressed | Uncompressed |
| **Auto** | Uncompressed | Opus |
| **Opus** | Opus | Opus |

- Opus must be chosen explicitly; the default is Uncompressed.
- The setting affects both receive audio and PC-microphone transmit audio.
- On a LAN connection the radio may ignore an Opus request and send uncompressed audio anyway.
- See [Low Bandwidth Connections](./low-bandwidth-connections.md) for when to use it.

### Smooth packet loss

**Smooth packet loss (conceal dropped audio packets)** is **on by default**. When a UDP audio packet from the radio is lost, AetherSDR fades the gap to silence (uncompressed audio) or uses Opus's own concealment (Opus audio) instead of splicing the next packet straight in. This removes the high-pitched click you otherwise hear on lossy Wi-Fi, VPN or SmartLink links. Concealment covers up to about 80 ms; a longer gap drops to clean silence.

### Prevent system sleep

**Prevent system sleep while connected** (on by default) stops the computer idling into sleep while a radio is connected, so long sessions keep their network and audio streams alive. It never stops the screen blanking or locking, and closing the lid still sleeps the computer. If you turned it off before, it stays off.

On Linux, GNOME and KDE block only automatic sleep, so choosing **Sleep** from the menu still works. Other desktops, such as Hyprland or Sway, use systemd-logind instead: there, choosing **Sleep** while connected asks for an administrator password, or untick this setting first.

### Automatic network modulation input (LAN/WLAN)

**Automatically select network modulation input (LAN/WLAN)** (on by default, stored per radio) applies when connected to a supported [Networked Icom](./networked-icom.md#pc-audio-and-data-modes) radio and is dimmed on radios that do not use it. While the radio is idle, AetherSDR reads the current modulation sources, selects **WLAN** or **LAN** for **DATA OFF MOD** (when **PC Audio** is on) and **DATA MOD** (or the active **DATA1–3 MOD** variant on dual-receiver models), and restores the original values on orderly disconnect. Uncheck it for a radio that uses a physical **MIC**, **USB** or **ACC** input during network sessions.

### Recording settings

| Setting | Meaning |
|---------|---------|
| **Record Mode** | **Client Side** (default) records on this computer; **Radio Side** uses the radio's own recorder |
| **Save to** | Folder for client-side recordings |
| **Auto-record on TX** | Start recording automatically when you transmit |
| **Idle timeout** | Stop recording after this many seconds of inactivity (10–3600 s, default 120 s) |
| **Record audio after noise reduction and AetherRX** | On (default): client-side recordings include AetherSDR's noise reduction and AetherRX processing. Off, or while Receive Sync is delaying the radio's audio: they are unprocessed. Applies to the next recording |

### Mic sources

| Source | Description |
|--------|-------------|
| **MIC** | Front-panel microphone jack |
| **BAL** | Rear balanced input |
| **LINE** | Rear line input |
| **ACC** | Accessory connector |
| **PC** | The computer microphone selected above, streamed to the radio |

## Troubleshooting

### No audio from the speaker

The panadapter and waterfall run but nothing comes out of the computer's speakers. PC Audio is off, the wrong output device is selected, or something is muted.

1. Check that **PC Audio** is on in the title bar.
2. Check the **Output** device on the **Audio** page.
3. Check that the slice is not muted, and that the title-bar speaker and master slider are not muted or at zero.
4. Turn on the **Audio** log category in **Help → Support & Diagnostics...** and look for device-open errors. See [Support and Logging](./support-and-logging.md).

More causes are listed in [Troubleshooting](./troubleshooting.md).

### "PC Audio Required for Client-Side Recording"

**Record Mode** is **Client Side**, which records the computer's audio, but PC Audio is off.

1. Turn **PC Audio** on in the title bar, or
2. Set **Record Mode** to **Radio Side** on radios that have a radio-side recorder.

### A notice says your microphone is very quiet

The computer's microphone peaked below -24 dBFS in the first three seconds of a voice transmission, measured on the mono signal that is transmitted, before any AetherTX processing or mic gain. When another microphone comes into use, for example because you chose it or because the previous one is gone, the three seconds start again and a notice about the previous one is removed. The notice appears once per transmission; the transmission itself goes ahead. TCI, DAX and voice-keyer audio never raise it.

1. Press **Open sound settings** on the notice and raise the microphone's input level. On macOS, **Raise input level...** offers to do it for you when the device allows it.
2. If the notice says the level is at its maximum, check the microphone itself or speak closer to it.
3. If you were not speaking in those three seconds, ignore the notice. When the microphone was silent, it offers no raise.

### The Aetherial Audio applet says the mic source is not PC

AetherTX processes only audio from the computer, and the radio's mic source is set to MIC, BAL, LINE or ACC.

1. Select **PC** as the mic source in the P/CW applet.
2. Check that the **Input** device on the **Audio** page is your microphone.

### Audio stutters or clicks on a remote link

The link has jitter or packet loss, and the audio buffer runs dry or packets go missing.

1. Raise **Audio Buffer** a little at a time from its 100 ms default.
2. Leave **Smooth packet loss** on.
3. Use Opus compression. See [Low Bandwidth Connections](./low-bandwidth-connections.md).
4. Watch **Tools → Network Diagnostics... → Audio Health** to see whether the buffer still empties.

## See also

- [Radio Setup](./radio-setup.md)
- [DAX Virtual Audio](./dax-virtual-audio.md): audio to and from digital-mode programs
- [Aetherial Audio](./aetherial-audio.md): AetherRX and AetherTX processing chains
- [Low Bandwidth Connections](./low-bandwidth-connections.md)
- [Troubleshooting](./troubleshooting.md)
