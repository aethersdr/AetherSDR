---
title: "RTTY Operation"
slug: "/rtty-operation"
description: "RTTY (Radio Teletype) is a digital mode that encodes text as two alternating audio tones — a Mark tone and a Space tone."
status: "Supported"
applies_to: ["FlexRadio", "Hermes-Lite 2", "Networked Icom (IC-705 and IC-7300MK2 supported, other models experimental)"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio, Hermes-Lite 2, Networked Icom (IC-705 and IC-7300MK2 supported, other models experimental)

:::

RTTY (Radio Teletype) encodes text as two alternating tones, **Mark** and **Space**. What you see in AetherSDR depends on the radio.

- **FlexRadio** shows the two tone lines and decodes text below the waterfall. You can [transmit from the keyboard](#transmitting-from-the-pane) or use [external software](#using-external-rtty-software).
- **[Hermes-Lite 2](./hermes-lite-2.md)** uses the same tone lines and decoder. Its **RTTY** mode is receive-only.
- **[Networked Icom](./networked-icom.md#pc-audio-and-data-modes)** uses the radio's native **RTTY** and **RTTYR** modes. The panadapter shows the carrier and the built-in RTTY decoder stays off.

On FlexRadio and Hermes-Lite 2, squelch is off in RTTY so it does not interrupt decoding. AetherSDR's client-side noise reduction is voice-only and stays off in RTTY.

## Setup

### Native RTTY on a networked Icom

Choose **RTTY** for a receive filter below the carrier or **RTTYR** for a filter above it. Both select native frequency-shift keying (FSK) with the radio's DATA flag off.

Set Mark and Shift on the radio. The radio does not report these tone settings to AetherSDR, so **Mark** and **Shift** on the VFO's **DSP** tab are dimmed. The panadapter shows the carrier without **M** and **S** lines. The two-tone tuning indicator and decoder pane are unavailable in both modes.

### Mark frequency

On FlexRadio, set **RTTY Mark Default** in **Settings → Radio Setup... → Phone & CW** (**Digital** group). The default is **2125 Hz**, the amateur RTTY standard. Other common values are listed under [Mark frequencies](#mark-frequencies).

The radio stores a global default (`rtty_mark_default`) that applies to all new RTTY sessions. AetherSDR reads this from the radio on connect.

On FlexRadio and Hermes-Lite 2, the decoder's **Mark** and **Mark** on the VFO's **DSP** tab show and set the same value for the selected slice.

### Shift

The shift is the frequency difference between the Mark and Space tones. The standard amateur RTTY shift is **170 Hz**. Other shifts exist (for example 850 Hz for military/commercial) but are uncommon on the amateur bands.

On FlexRadio and Hermes-Lite 2, the decoder's **Shift** and **Shift** on the VFO's **DSP** tab show and set the same value for the selected slice. The panadapter's lower tone line sits that far below the upper one.

On FlexRadio, changing the shift leaves the receive filter as it is. Choose a filter wider than the shift, for example **1K** for an 850 Hz shift. AetherSDR centers it between the tones. On Hermes-Lite 2 the default filter follows the shift, and a custom filter widens if the tones no longer fit.

## Using RTTY

### Tuning with the Mark and Space lines

RTTY transmits binary data by switching between two audio frequencies, Mark and Space (see [Mark and Space tones](#mark-and-space-tones)). The difference between them is the **Shift** — by default 170 Hz, the standard amateur RTTY shift.

In **RTTY** mode on FlexRadio and Hermes-Lite 2, two dashed vertical lines on the panadapter show **M** (Mark) and **S** (Space). They move with your VFO frequency.

When you tune to an RTTY signal, position the two dashed lines on the signal's two tones: the line at the dial on the higher-frequency tone, the other on the lower-frequency tone. When both tones fall on the lines, the signal is properly tuned and can be decoded.

Most stations send mark on the higher tone, and copy with the decoder's **REV** off. Some send mark on the lower tone. For those, turn **REV** on and leave the dial where it is: the lines stay put, and their letters and colors change places, so the line at the dial reads **S** and the lower one **M**.

<img src="/img/screens/rtty-ms-lines.png" width="680" alt="Panadapter zoomed to a few kilohertz in RTTY mode. A shaded passband holds a dashed red line marked S and a dashed green line marked M, 170 Hz apart, beside the VFO flag reading 14.083.500 in RTTY mode. The flag's DSP tab is open: noise-filter buttons, the AetherRX and AetherTX launchers, a Parameters row, and Mark 2125 and Shift 170, each between a left and a right arrow button." />

*RTTY mode on a narrow span: the red S (space) and green M (mark) lines sit inside the passband. The VFO's DSP tab is open, showing Mark 2125 and Shift 170.*

```
Panadapter view (RTTY mode):

    S           M
    |           |        ← dashed lines on panadapter
    ┊    ╱╲     ┊╱╲
    ┊   ╱  ╲    ╱  ╲
    ┊──╱────╲──╱────╲──
    ┊ ╱      ╲╱      ╲
  Space     Mark
  tone      tone
  (2295 Hz) (2125 Hz)   ← in the slice's audio

  ←── 170 Hz shift ───→
```

**DIGU**, **DIGL** and [native Icom RTTY and RTTYR](#native-rtty-on-a-networked-icom) show the carrier marker without the tone lines.

### Built-in RTTY decoder

On FlexRadio and Hermes-Lite 2, select a slice in **RTTY** with **RTTY Decode** enabled. The pane below the waterfall shows decoded text (Baudot/ITA2, with LTRS/FIGS shift tracking). Its controls are listed under [Decoder controls](#decoder-controls). Enabling **RTTY Decode** does not open the pane in native Icom **RTTY** or **RTTYR**.

The stats bar updates about twice a second. Its level bar and **LOCKED** / **UNLOCK** follow how cleanly recent characters were received: a full bar and LOCKED on a clean copy, an empty bar and UNLOCK when nothing is being decoded, a steady carrier included. LOCKED means the decoder is receiving clean characters, not that the text is right. If the text is garbage, press **REV**. The dB figure compares the two tones over the same characters, so it depends on the shift as well as the signal: with the AetherSDR decoder a clean copy reads about 6 dB at 170 Hz and 45.45 baud, about 3 dB at 85 Hz and about 9 dB at 850 Hz, and with the fldigi decoder about 14 dB at each of them. Each letter is colored by how cleanly it was received: green, yellow, orange, then red. Green means clean and red means doubtful, not wrong: on a strong signal many red letters are still right. A clean letter can also be wrong, for example after a missed shift between letters and figures. On a signal too weak to read, the colors tell you nothing.

When you select an RTTY slice on another panadapter, its decoder uses your latest **Baud**, **REV** and **Sens** settings. On FlexRadio, the radio holds **Mark** and **Shift** (`rtty_mark` and `rtty_shift`) for each slice. A new slice starts at a 170 Hz shift. Hermes-Lite 2 keeps both settings per receiver across restarts.

<img src="/img/screens/rtty-decoder-pane.png" width="1226" alt="The bottom of a zoomed panadapter in RTTY mode. Under the waterfall, the decoder pane's control row reads RTTY, (selected slice), Mark: 2125, Shift: 170, Baud: 45.45, a REV button, a Sens slider, a green tuning bar with a lock status, and CPY ALL, CLR and close buttons, above an empty text area." />

*The RTTY decoder pane under the waterfall, with Sens raised to about 38.*

#### Choosing the decoder

The list after **Sens** picks the receive decoder. One runs at a time, and the choice is remembered.

- **AetherSDR** (default): AetherSDR's own decoder.
- **fldigi**: the RTTY receiver of fldigi 4.2.13, built into AetherSDR. fldigi itself does not need to be installed or running.
- **DeepRTTY**: a neural decoder for weak or fading signals. It decodes 45.45 baud with 170 Hz shift only, and its text comes about 2 seconds late. Not available on Intel Macs. See [DeepRTTY](#deeprtty).

**Mark**, **Shift**, **Baud** and **REV** apply to every decoder. Each decoder keeps its own **Sens**. Switching the decoder clears the text.

With **fldigi** selected, a **⚙** button holds that decoder's own settings, and a label beside it shows how far its AFC (automatic frequency control) has moved from Mark. AFC follows a signal that is slightly off tune; it moves only the decoder, never the radio or the M and S lines. See [fldigi decoder settings](#fldigi-decoder-settings).

#### DeepRTTY

**DeepRTTY decodes only 45.45 baud with 170 Hz shift**, the usual amateur RTTY setting. For any other speed or shift, use the AetherSDR or fldigi decoder. **Mark** can have any value above 0 Hz.

DeepRTTY ([e04/DeepRTTY](https://github.com/e04/DeepRTTY)) reads whole stretches of the signal at once, so it can copy stations that the other two decoders print only in pieces. That takes time:

- Text appears about 2 seconds after it was sent.
- After you tune, or change **REV** or **Mark**, it listens for about 7 seconds before the first text, and the stats bar says so. Tune first, then wait.
- When a station finishes, wait for its last text before you tune, or change **REV** or **Mark**: text that has not appeared yet is lost. Allow about 3 seconds, or more with a longer [decode interval](#deeprtty-decoder-settings).
- It takes some processor time, more than the other two decoders. If the stats bar keeps going back to **Listening** when you have not tuned or changed a setting, the computer may not be keeping up, and some text is lost. Choose a longer [decode interval](#deeprtty-decoder-settings).

Its model is not part of the AetherSDR download. The first time you select DeepRTTY, AetherSDR downloads the model (about 14 MB) from its own published source and checks it; the stats bar shows the progress. **Cancel** stops the download, and **Retry** appears if it fails or you cancel it. A canceled download does not start again until you click **Retry**, switch to another decoder and back, or restart AetherSDR. After that the model is kept and works offline. If the stats bar shows **Model unavailable**, choose another decoder.

If **Baud** or **Shift** is set to something else, the stats bar says so and no text is printed. Because the model gives no signal-to-noise figure, the bar shows how late the text is in place of the dB figure.

A letter is colored by how sure the model is of it and of the last change between letters and figures before it, since one wrong change spoils everything that follows. DeepRTTY uses the usual rhythm of words and numbers as well as the tones, so on a very weak signal it can print a wrong letter that looks believable. Wait for the repeat before you trust a callsign.

With the wrong **REV** it prints little or nothing.

#### Starting settings

These suit most amateur RTTY and are the defaults. Tune so that both blocks of the [tuning indicator](./vfo-widget.md#tuning-indicator-cw-and-rtty) are green, then change one setting at a time.

| Setting | Start with | Change it when |
|---|---|---|
| **Mark** / **Shift** / **Baud** | 2125 / 170 / 45.45 | The station uses another shift or speed. |
| **REV** | Off | The text is garbage, or with DeepRTTY there is no text at all. |
| **Sens** | 0 | Noise fills the pane. Raise it in small steps: every step hides some correct letters too. |
| **AFC** and **Squelch** (fldigi) | Both on, squelch level 5.0 | A weak station prints nothing: lower the squelch level first. Squelch can also cut parts of a strong station, sooner at higher speeds, with quiet audio or a very clean signal: turn both off. |

#### Which audio is decoded

Like the [CW Decoder](./cw-decoder.md), the RTTY decoder follows the **selected slice**. On a FlexRadio, assign a **DAX RX channel** to that slice and the decoder reads it alone, regardless of speaker gain, mute or other slices. Without one it uses the shared receive audio and shows **RX: shared audio**.

#### Closing and reopening the pane

Closing the pane with **✕** turns the decoder off, and it stays closed on later RTTY slices. To bring it back on FlexRadio or Hermes-Lite 2, open **Settings → Radio Setup... → Phone & CW** and set **RTTY Decode** (in the **Digital** group) to **Enabled**.

### Transmitting from the pane

On a **FlexRadio**, the line under the received text transmits RTTY without other software. Other radios do not show the line.

1. Set the slice to **RTTY** and make it the transmit slice. Check your frequency, antenna and **RF Power**.
2. Type in the box. Nothing is sent yet.
3. Press **Send** to send the text and return to receive, or **TX** to stay on the air while you type more. With nothing left to send, the radio sends the RTTY idle signal.
4. End with **Stop**, or press **TX** again: the rest of the text and a new line go out, then the radio returns to receive.

**Abort** returns to receive at once, and what was not sent stays in the box. Text appears among the received text, in its own color, as it goes out.

**Mark**, **Shift**, **Baud** and **REV** are the decoder's, so you transmit on the tones you receive on. With **REV** off, mark goes out on the higher tone, as most stations send it. Changes to them take effect at the next transmission.

RTTY runs the transmitter at full power for as long as it is on. Use a power your radio, amplifier and antenna can hold.

The radio also returns to receive at once, keeping the unsent text, when:

- nothing has been typed for the idle limit (30 seconds unless you change it);
- the radio's transmit time-out is reached;
- you close the pane or select another slice, the slice leaves RTTY, or another slice becomes the transmit slice;
- you press another transmit control: **MOX**, **TUNE**, **ATU**, a CW key, a footswitch connected to the computer, or a program that keys over CAT. It does not transmit on the same press: use it again;
- you press a footswitch or PTT connected to the radio itself. The radio then stays in transmit until you release it.

A program connected over TCI, the voice keyer on this computer, AetherModem and the WSPR beacon do not start while RTTY is transmitting. One that was already waiting to key when RTTY started, for example for its transmit stream, ends the RTTY over when it keys, as another transmit control does, and does not transmit on that attempt either.

### Using external RTTY software

On radios with DAX, you can connect external RTTY software such as MMTTY or fldigi through AetherSDR's DAX virtual audio and CAT control. [Networked Icom](./networked-icom.md#ft8-wspr-and-other-digital-modes) does not offer DAX.

1. **Enable DAX** — Assign a DAX channel (for example DAX 1) to the slice and make sure DAX is running in the **DAX** applet. This routes the slice's receive audio to a virtual audio device your RTTY software can open.
2. **Set up CAT** — In the **CAT** applet, enable a port (rigctld, TS-2000 or Flex dialect, or a virtual serial port on Linux/macOS). Your RTTY software uses it to key the radio and read the frequency.
3. **Select RTTY mode** — Switch the slice to **RTTY** to receive. On Hermes-Lite 2 this mode is receive-only. To send RTTY on that radio, use AFSK as described below.
4. **Use DIGU/DIGL for AFSK** — If your RTTY software generates audio-frequency shift keying (AFSK) rather than expecting the radio to do FSK, use DIGU or DIGL mode instead of RTTY. The Mark/Space lines and the built-in decoder do not appear in DIGU/DIGL, since the demodulation is handled by your software.

See [DAX Virtual Audio](./dax-virtual-audio.md) and [CAT Control](./cat-control.md) for setup details.

## Reference

### Mark and Space tones

| Tone | Meaning | Default frequency |
|------|---------|-------------------|
| **Mark** (M) | Binary 1 — the "key down" tone | 2125 Hz |
| **Space** (S) | Binary 0 — the "key up" tone | 2125 + 170 = 2295 Hz |

These are the tones in the slice's audio on FlexRadio and Hermes-Lite 2. **RTTY** receives lower sideband, so the lower tone on the air is the higher one in the audio. With **REV** on, mark and space change places.

### Decoder controls

| Control | Options | What it does |
|---|---|---|
| **Mark** | 500, 850, 915, 1000, 1275, 1700, **2125**, 2210 Hz | The slice's Mark tone, the same value as **Mark** on the VFO's **DSP** tab. A mark set there in 25 Hz steps (for example 2150 Hz) is listed as its own entry. |
| **Shift** | 45, 50, 75, 85, 100, **170**, 182, 200, 240, 425, 450, 500, 850 Hz | The slice's mark-to-space shift, the same value as **Shift** on the VFO's **DSP** tab; the panadapter's lower tone line follows it. A shift set there in 5 Hz steps (for example 175 Hz) is listed as its own entry. |
| **Baud** | **45.45**, 50, 75, 100, 110, 150, 300 | Symbol rate |
| **REV** | On / **off** | Swap mark and space, for a station that sends mark on the lower tone. No retuning is needed. |
| **Sens** | 0–100 (default 0) | Display squelch: hides characters the decoder is not confident about, so noise between transmissions doesn't fill the pane. 0 shows everything; 23 hides the red letters, 45 the orange ones too, and 78 keeps only the green ones. Display only — nothing is retuned. |
| **Decoder** | **AetherSDR**, fldigi, DeepRTTY | The receive decoder. See [Choosing the decoder](#choosing-the-decoder). |
| **⚙** | — | The selected decoder's own settings. Shown for **fldigi** and **DeepRTTY**. |
| **CPY ALL** | — | Copy all decoded text to the clipboard |
| **CLR** | — | Clear the text |
| **✕** | — | Close the decoder pane |

### Transmit controls

| Control | Keys in the box | What it does |
|---|---|---|
| Text box | — | What is still to be sent. **Enter** sends a new line, **Backspace** removes the last character not yet sent. |
| **TX** | **Ctrl-T** | Transmit: sends the text, then idles while you type. Pressed again, the same as **Stop**. |
| **Stop** | **Ctrl-R** | Send the rest of the text and a new line, then return to receive |
| **Send** | — | Transmit the text and return to receive |
| **Abort** | **Esc** | Return to receive now and keep the text not yet sent |
| **⚙** | — | The transmit settings below, while not transmitting |

These keys work only while the text box has focus; pressing **TX** or **Send** puts it there. On macOS, use **Command** instead of **Ctrl**. **RTTY Transmit**, **RTTY Send**, **RTTY Stop** and **RTTY Abort** can also be mapped to a [key](./keyboard-shortcuts.md) or a [MIDI control](./midi-controller-mapping.md); none has a default key.

### Transmit settings

Saved for each radio. All but the last two are fldigi's own transmit settings.

| Setting | Options | What it does |
|---|---|---|
| **Stop bits** | 1, **1.5**, 2 | Length of the stop signal after each character |
| **Figures** | **US-TTY**, ITA2 | Which punctuation set to send |
| **Unshift on space** | **On** / off | Send a shift to letters before every space, for receivers that return to letters after one |
| **CR CR LF** | On / **off** | Send two carriage returns before each line feed |
| **Auto CR LF** | **On** / off | Start a new line after **Auto CR LF after** characters (68–80, default 72) |
| **LTRS at key-up** | 0–10 (default 2) | Letters-shift characters sent first, so receivers can synchronize |
| **Shaped keying** | **On** / off | Round the edges between the tones for a narrower signal |
| **Soft start** | On / **off** | Fade the tones in over **Soft start length** (0–500 ms, default 100). With **Shaped keying** on, they also fade out at the end. |
| **Drive level** | −60 to 0 dBFS (default −4) | How hard the tones drive the radio's transmitter. It is not output power: set that with **RF Power**. Lower it if the ALC shows compression. |
| **Unkey when idle for** | 5–180 s (default 30) | Return to receive after this long with nothing to send. It cannot be switched off. |

### fldigi decoder settings

These are fldigi's receive settings. Your choices are saved with the decoder.

| Setting | Options | What it does |
|---|---|---|
| **AFC** | **On** / off | Follow a signal that is slightly off tune. Turning it off puts the decoder back on Mark. |
| **AFC speed** | Slow, **Normal**, Fast | How quickly AFC follows. |
| **Squelch** | **On** / off | Print nothing while the signal is below the squelch level. |
| **Squelch level** | 0–100 (default 5.0) | How far the two tones must stand out from what lies between them, on fldigi's own scale. |
| **Decode** | **Both tones**, Mark only, Space only | Use one tone when the other is faded or covered by interference. With one tone gone, correct letters can still show red with UNLOCK, so keep **Sens** at 0. |
| **Unshift on space** | **On** / off | Return to letters after every space. |
| **Figures** | **US-TTY**, ITA2 | Which punctuation set to print. |
| **Lowercase** | On / **off** | Print the text in lowercase. |

With **Squelch** off, AFC also follows noise and can drift away from Mark between transmissions. If you leave squelch off, turn **AFC** off too.

### DeepRTTY decoder settings

| Setting | Options | What it does |
|---|---|---|
| **Decode interval** | **1 s**, 2 s, 4 s | How often the last 6 seconds are decoded. A longer interval takes less processor time, and the text comes later: about 4 seconds at 2 s and 7 seconds at 4 s. 4 s is the longest, because each decode must overlap the one before it within those 6 seconds. |
| **Unshift on space** | **On** / off | Return to letters after every space. |

### Mark frequencies

| Mark frequency | Usage |
|----------------|-------|
| 2125 Hz | Amateur radio standard (default) |
| 2295 Hz | Commercial / maritime RTTY |
| 1275 Hz | Some European stations |

### Recommended RTTY software

| Software | Platform | Notes |
|----------|----------|-------|
| **fldigi** | Linux, macOS, Windows | Full-featured, supports many digital modes |
| **MMTTY** | Windows | Classic RTTY-specific decoder |
| **WSJT-X** | Linux, macOS, Windows | Primarily FT8/FT4, but connects via the same DAX/CAT path |

### Typical RTTY operating frequencies

| Band | Frequency range | Notes |
|------|----------------|-------|
| 80m | 3.580 – 3.600 MHz | RTTY/Data segment |
| 40m | 7.040 – 7.080 MHz | RTTY activity center ~7.080 |
| 30m | 10.130 – 10.150 MHz | RTTY ~10.143 |
| 20m | 14.080 – 14.100 MHz | RTTY activity center ~14.085 |
| 15m | 21.080 – 21.100 MHz | RTTY ~21.085 |
| 10m | 28.080 – 28.100 MHz | RTTY ~28.085 |

## Troubleshooting

### Mark/Space lines are in the wrong position

The Mark frequency may not match the station you're receiving. Most amateur stations use 2125 Hz Mark / 170 Hz Shift.

1. Check **Mark** and **Shift** on the VFO's **DSP** tab. On FlexRadio, also check **RTTY Mark Default** in **Settings → Radio Setup... → Phone & CW**.

### I don't see the M/S lines

On FlexRadio and Hermes-Lite 2, check that the slice mode selector shows **RTTY**. **DIGU** and **DIGL** show a carrier marker. On a networked Icom, the carrier marker is expected in both **RTTY** and **RTTYR**. Set Mark and Shift on the radio.

### The decoder pane doesn't appear

The pane is unavailable in [native Icom RTTY and RTTYR](#native-rtty-on-a-networked-icom). On FlexRadio and Hermes-Lite 2, check the selected slice and the decoder setting.

1. Select the slice and set it to RTTY.
2. If you closed the pane earlier, set **RTTY Decode** to **Enabled** in **Settings → Radio Setup... → Phone & CW**.

### The decoder prints gibberish between transmissions

The decoder is printing noise while it has no lock.

1. Raise **Sens** on the decoder bar. Noise decodes as mostly red and orange letters, which 45 hides.
2. With the **fldigi** decoder, check that **Squelch** is on in its **⚙** menu.

### Audio sounds like two alternating tones but no decode

On a networked Icom, hearing the tones without a decoder pane is expected in **RTTY** and **RTTYR**. On FlexRadio and Hermes-Lite 2, check the tone positions and decoder settings.

The built-in decoder stays idle while **Mark** is 0 Hz. It resumes automatically when **Mark** is above 0 Hz.

The **fldigi** decoder also stays idle while **Mark**, or **Mark** plus **Shift**, is above 3900 Hz. Use the **AetherSDR** decoder there.

1. Tune until both blocks of the [tuning indicator](./vfo-widget.md#tuning-indicator-cw-and-rtty) on the VFO flag are green: the tones are on the lines.
2. Look for **LOCKED** in the decoder pane: the decoder is reading characters. If it shows **UNLOCK**, check that **Shift** and **Baud** match the signal.
3. Read the text. If it is garbage, press **REV**: the station may be sending mark and space the other way round. With **DeepRTTY** the wrong REV shows as little or no text and **UNLOCK**, so try **REV** there too.
4. If you use external software with DAX, verify that the DAX channel is routing audio correctly.

## See also

- [CW Decoder](./cw-decoder.md)
- [DAX Virtual Audio](./dax-virtual-audio.md)
- [CAT Control](./cat-control.md)
- [WSJT-X Integration](./wsjt-x-integration.md)
- [Hermes-Lite 2](./hermes-lite-2.md)
- [Networked Icom](./networked-icom.md#pc-audio-and-data-modes)
