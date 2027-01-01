---
title: "VFO Widget"
slug: "/vfo-widget"
description: "Every slice has a VFO widget (the \"flag\") floating on the spectrum next to its frequency marker."
---

Every slice has a VFO widget (the "flag") floating on the spectrum next to its frequency marker. It shows the frequency and a signal meter, and its tabs give quick access to the slice's audio, DSP, mode, RIT/XIT and DAX settings.

<img src="/img/screens/vfo-flag.png" width="316" alt="VFO flag for slice A. The top row shows the RX antenna ANT1, the TX antenna ANT1, the filter width 2.7K, SPLIT, a red TX badge and the slice letter A. The large frequency readout reads 14.250.000, above a signal meter with a dBm reading. The bottom row has the speaker, DSP, USB, X/RIT and DAX tabs. A column of small close, lock, record and play buttons sits to the left of the flag." />

*The VFO flag for slice A, with its close, lock, record and play buttons on the left edge.*

## Using the VFO flag

### Frequency display

- Shows the slice frequency in `MM.KKK.HHH` format.
- **Double-click** to type a frequency directly. Accepts `14.225` (MHz), `14225` (kHz), `14225000` (Hz) or `14.225.000` (dotted). Until you start editing, the box follows the slice if something else retunes it.
- On XVTR bands: `1446` = 144.6 MHz (the decimal goes after the third digit).
- Click the slice letter badge to **collapse** the flag to a compact label; click the collapsed label to expand it again. Right-click → Add Spot works in both forms.
- **View → VFO Font Size** sets the default frequency size (Small, Medium or Large). On **AetherSDR 2027**, the frequency starts at Medium unless you pick another size.

### Flag style (AetherSDR 2027)

On the **AetherSDR 2027** theme, **View → VFO Flag Style** switches every VFO flag live between five glass finishes (on **AetherSDR 2026** and **Default Light**, the menu is dimmed because those themes draw the classic flat flag):

| Style | Look |
|-------|------|
| **Chrome Prism** | Lit glass in a brushed chrome rim with a recessed frequency well (showing faint unlit segments), signal-reactive bottom glow, glass signal tube, faceted badges, and matching SmartMTR. Turns red while transmitting. |
| **Clear Obsidian** *(default)* | Smoked translucent obsidian glass with a 1 px top bevel, sapphire rim, and quiet bottom glow so live spectrum traces show softly behind the flag. |
| **Frosted Obsidian** | Denser satin obsidian with a static frosted sheen matching the applet headers for higher contrast over busy bands. |
| **Anchored Edge Glass** | Translucent obsidian with a luminous rail and soft inward glow along the edge touching the VFO tuning line (flips sides with the flag and shifts warm red while transmitting). |
| **Adaptive Frost** | Clear Obsidian while compact, stepping to Frosted Obsidian whenever a tab or meter selector is open. |

<img src="/img/vfo/flag-styles.png" width="940" alt="The same VFO flag at 14.225.000 in each style. Chrome Prism has a bright chrome rim, a dark recessed frequency well with glowing digits and a cyan edge. Clear Obsidian is see-through dark glass. Frosted Obsidian is denser and grainy. Anchored Edge Glass has a bright rail down its right edge. Adaptive Frost looks like Clear Obsidian, and like Frosted Obsidian with its DSP tab open." />

### Tuning indicator (CW and RTTY)

In CW, CWL and RTTY, a row of small segments to the left of the frequency shows how far the signal you are listening to is from where the slice expects it: your CW pitch, or in RTTY the two tones. It appears on the active slice's flag only. While the **DUP+** or **DUP−** badge shows, the indicator is hidden: click the badge to set simplex and it returns.

- The pointer above the middle segment marks the pitch. One block lights up: **green** in the middle when you are within 20 Hz, **amber** to the side when you are off.
- Each side segment covers 40 Hz. The filter sets how many there are: 7 at 150 Hz and wider, 5 at 100 Hz, 3 at 50 Hz.
- **Block on the right:** you are tuned above the signal. Tune down. **Block on the left:** you are tuned below it. Tune up.
- Hover over the bar to read the offset: **centered**, **no signal**, or the offset in hertz, for example **tuned 40 Hz high**. Screen readers announce the same text.
- No block means **no signal**: nothing steady enough to read, or two signals too close together to tell apart.
- In a 50 Hz filter, noise alone can, rarely, light the block for a moment. At 100 Hz and wider this was not seen in testing.
- It searches the receive filter plus half its width on either side, up to 150 Hz from the pitch. As you turn the dial, the block follows the last trusted signal while it is still in the search range and new audio arrives. A jump away clears the block until there is a steady reading at the new frequency. Between characters and words, the last reading can stay for about 2.5 seconds.

In RTTY the same bar shows the two tones side by side: the lower tone on the left and the upper tone on the right, as on the panadapter. The left pointer stands for the panadapter's lower tone line, the right pointer for the upper one, at the dial. Each tone has three segments and its own block: **green** in the middle one when that tone is within 20 Hz, **amber** to the side when it is off. The tones are named lower and upper, never mark and space, because the bar cannot tell a normal station from a reversed one; REV does not change the bar.

- **Both blocks green:** both tones are within 20 Hz. Only then does the bar read **centered**.
- **Both blocks on the right:** you are tuned above the station. Tune down. **Both on the left:** tune up. Hover reads, for example, **tuned 30 Hz high**.
- **Blocks on different sides, one block green and one amber, or only one block:** the station's shift is not your Shift, or only one tone is on the air (a station idling on one tone). Hover names each tone, for example **lower tone tuned 30 Hz high, upper tone centered**.
- Set your Shift to the station's before you tune. If your Shift is about half the station's, for example 85 Hz on a 170 Hz station, the bar can show **centered** for a few seconds on the middle of the station's two tones.
- A second station within about 29 Hz of either tone can go undetected because the indicator ignores nearby keying sidebands.
- Each tone is searched up to 60 Hz either side of its line (less at shifts under 144 Hz). Further off, the bar may read one tone or none. At a shift under 100 Hz, such as 85 Hz, it reads a station only when the station is close to the tone lines. Under about 70 Hz it may show no signal even when you are on the station.

In both modes:

- While you transmit, and for half a second after, the bar shows no signal.
- It works with any CW or RTTY decoder and with the decoder panel closed. On Flex, without a DAX RX channel assigned to the active slice, the tooltip and screen reader say **RX: shared audio**. This audio mixes all audible slices and follows speaker gain and mute. To listen to the active slice on its own, assign it a DAX RX channel (1–8). If that channel's transport is unavailable, the bar reports **RX: unavailable**.

### Meter

Below the frequency is the signal meter. **Click it** to choose between the classic **S-Meter** bar and **SmartMTR**, which adds min/max extremes markers, numeric values and a transmit meter (Mic Level, SWR, Power or Compression). New installs start with SmartMTR; upgrading keeps the meter you had. The choice applies to every flag. Full details are on [Meters](./meters.md).

<img src="/img/screens/vfo-meter-selector.png" width="316" alt="VFO flag with the meter selector open below the tab row: S-Meter (selected) and SmartMTR buttons, a Show extremes checkbox, Extremes speed Medium, Show values None, TX meter None and a Show meter type checkbox." />

*Clicking the meter under the frequency opens the meter selector on the flag.*

### Slice buttons

Beside the flag:

- **✕** — close the slice
- **🔓 / 🔒** — lock the frequency (prevents tuning; a "LOCKED" notice appears if you try)
- **⏺** — record slice audio (pulses red while recording)
- **▶** — play the recording (enabled once one exists)

#### Record & Play

Where recordings are made is set in **Settings → Radio Setup... → Audio → Recording**:

- **Client Side** (the default) records on this computer, including AetherSDR's CW sidetone.
- **Radio Side** records in the radio (FlexRadio). On radios without a recorder, Radio Side is dimmed with the reason, and REC/PLAY record on this computer instead.

To transmit a radio-side recording as a voice keyer, press MOX first, then ▶.

### Badges

- **TX** — red when this slice is the transmit slice; gray otherwise. Click a gray TX badge to move transmit to this slice.
- **SPLIT** / **SWAP** — split operation. Click **SPLIT** to create a transmit slice; on the transmit slice the badge reads **SWAP**. Right-click for the split menu. See [Split Operation](./split-operation.md).
- **⇄** — this slice is linked to another with **Link Slice**. See [Multi-Slice Operation](./multi-slice-operation.md).
- **ST** — shown left of the frequency while **Stereo** is on. Lit when the station's AM stereo pilot is locked; gray while it plays mono. See [AM stereo (C-QUAM)](#am-stereo-c-quam).

### AM stereo (C-QUAM)

AetherSDR can decode C-QUAM AM stereo broadcasts on the computer.

1. Tune a slice to the station in **AM** or **SAM**.
2. Open the 🔊 audio tab and press **Stereo** (shown only in AM and SAM). It is dimmed, with the reason in its tooltip, when the radio has no DAX IQ and no KiwiSDR is the slice's RX antenna.
3. The **ST** badge appears. It lights within a few seconds once the station's 25 Hz stereo pilot is found; until then, and for stations that broadcast in mono, you hear mono.

The slice's filter width sets the audio bandwidth. One slice at a time can use **Stereo**; turning it on for another slice moves it there. Changing the slice to any other mode turns it off. On a FlexRadio, changing bands turns it off too.

Where the stereo comes from depends on the slice's receiver:

- **FlexRadio:** AetherSDR decodes the panadapter's DAX IQ on channel 1 and mutes the radio's own AM audio for that slice while stereo is playing. If the IQ stops, the radio's mono audio comes back by itself. The stereo audio plays through AetherSDR, so it needs **PC Audio** on; with PC Audio off you keep hearing the radio's mono. The stereo audio is silent while you transmit, and returns a moment after you unkey; in full duplex it keeps playing. Turning **Stereo** on or retuning may recenter the panadapter on the slice; if you drag the panadapter too far from the station, you hear mono until it is back in range. While stereo plays, the slice's mute button and Mute All silence the stereo audio. It needs a radio with DAX IQ and DAX IQ channel 1 free (not used by WFM, the DAX IQ applet or TCI).
- **KiwiSDR or Web-888:** when the slice uses one as its RX antenna, AetherSDR asks the receiver for IQ and decodes it. See [KiwiSDR and Web-888](./kiwisdr-and-web-888.md).

### Filter widen and narrow shortcuts

The **Filter Widen** / **Filter Narrow** actions (keyboard, MIDI or controller) change the filter width by 100 Hz in the right direction for the mode: USB, CWU, DIGU and RTTY move the upper edge; LSB, CWL and DIGL move the lower edge. See [Keyboard Shortcuts](./keyboard-shortcuts.md).

## Reference

### Tabs

Click a label along the bottom of the flag to open its tab. Controls the slice's radio cannot use are dimmed, with the reason in the tooltip.

#### 🔊 Audio

<img src="/img/screens/vfo-audio-tab.png" width="252" alt="VFO flag tuned to 14.250.000 USB with the speaker tab open. AF, SQL and pan sliders are shown. The AGC row contains a Med selector, enabled threshold slider at 41 and a lit Auto button on the right." />

*The VFO flag audio tab with radio Auto AGC-T enabled.*

- **AF** slider with mute
- **Pan** (left/right) with a center marker. This slider is dimmed when the Icom receiver supplies a single mono feed.
- **SQL** — squelch on/off and level. When the receiver reports the gate, the slider dims while the gate is closed. Its tooltip shows the gate state for this slice.
- **Stereo** — AM and SAM only: decode C-QUAM AM stereo. See [AM stereo (C-QUAM)](#am-stereo-c-quam).
- **AGC-T** — AGC mode (Off / Slow / Med / Fast) and threshold
- **Auto** — radio-controlled AGC threshold, independent of AGC speed. The
  slider remains enabled; moving it returns threshold control to manual.
  Availability and license requirements match the [RX applet](./rx-controls.md#agc).

#### DSP

The radio's own noise-reduction and filter toggles for the current mode, with level sliders where they apply: **NR**, **NB**, **ANF**, **NRL**, **ANFL**, the SmartSDR+ filters **NRS**, **RNN**, **NRF** and **ANFT**, plus **APF** in CW and **MN** (manual notch) on radios that have it. On a FlexRadio, filters the radio does not have or is not licensed for are dimmed, and the tooltip says why. Right-click a button for a quick parameter popup.

On radios whose noise blanker runs in AetherSDR (Hermes-Lite 2 and ANAN-G2),
**NB** cycles Off → **NB** → **NB2** → Off. NB2 rebuilds the blanked stretch
from the samples on either side instead of silencing it, and while it runs an
**NB2** fill row appears: **Zero**, **Sample hold**, **Mean hold**,
**Hold sample** or **Interpolate**.

**Advanced DSP…** opens a separate window for this slice. You can keep it open while tuning.
The button stays visible when editing is unavailable. The tooltip and screen reader description
explain why. See [Advanced parameters](./dsp-noise-mitigation.md#advanced-parameters)
for the controls, supported radios and firmware requirements.

The **Parameters:** selector and **Reset** button restore radio DSP parameters to firmware defaults. Choose a target, then press **Reset**; selecting alone does nothing. **All** includes NB and APF levels and preserves every algorithm's on/off state. Reset requires supported firmware, mode, slice ownership and, for advanced targets, entitlement. Unavailable targets stay visible and dimmed with reasons; if the selected target becomes unavailable, Reset is also dimmed and explains the restriction. See [Resetting radio DSP parameters](./dsp-noise-mitigation.md#resetting-radio-dsp-parameters) for requirements and scope.

The same tab has the **AetherRX** and **AetherTX** launchers, always the same width, which open AetherSDR's own receive and transmit audio chains. The client-side noise reduction methods (NR2, RN2, NR4, NNR, DFNR, BNR, MNR) live in **AetherRX**, not on this tab; see [Aetherial Audio](./aetherial-audio.md) and [DSP Noise Mitigation](./dsp-noise-mitigation.md).

The **DSP** tab label is color-coded: green when any radio DSP or client noise reduction is active, gray when everything is off, cyan while the tab is open.

On FM, NFM, DFM and DSTR the tab becomes **OPT** (repeater offset and direction, simplex and reverse; CTCSS tones on FM, NFM and DFM only).

<img src="/img/screens/vfo-dsp-tab.png" width="252" alt="Slice A with NR enabled, the NR slider at 73 and Advanced DSP below it." />

*The DSP tab keeps the level slider above the Advanced DSP button.*

#### Mode tab

Labeled with the current mode (for example **USB**):

<img src="/img/screens/vfo-mode-tab.png" width="316" alt="VFO flag with the USB tab open below the frequency. It shows a mode drop-down set to USB, quick mode buttons USB (lit), CW and AM, filter presets 1.8K, 2.1K, 2.4K, 2.7K (lit), 2.9K, 3.3K, 4K and 6K, a Marker: 3px button, a lit Filter Edge button and an Adaptive RX filter checkbox, unticked." />

*The VFO flag with the mode tab (USB) open: mode selector, mode buttons, filter presets and the Adaptive RX filter switch.*

- mode selector and quick mode buttons;
- per-mode filter preset grid;
- **Marker:** button that cycles this slice's frequency marker Off → 1 px → 3 px, and a filter-edge toggle. These override the defaults set in **View → VFO Marker Size** (Off / 1 px / 3 px, default 3 px) and **View → VFO Filter Edge** (Show / Hide, default Show). Changing a View default updates every flag without overwriting a per-slice choice.

In NT (NAVTEX) mode, the factory presets keep the low cut at 95 Hz. The **100** preset spans 95–195 Hz, and **1.5K** spans 95–1595 Hz.

##### Adaptive RX filter (USB and LSB)

Under the filter presets in USB and LSB, **Adaptive RX filter** automatically fits the receive passband to the width of the signal you are hearing.
The checkbox is unavailable on Icom receivers with saved FIL slots to protect their stored widths.

| Control | Choices |
|---------|---------|
| **Adaptive RX filter** | On / off |
| **Lo cut** / **Hi cut** | The limits the fit may use |
| **SNR** | Sensitive, Normal (default), Strong |
| **Speed** | Fast, Normal (default), Slow |
| **Splat** | Tight, Normal (default), Wide — splatter rejection |
| **Het** | Off (default) / On — narrows away from a strong heterodyne at the passband edge |

While a fit is applied, the filter readout shows **AUTO**. Adaptive fitting pauses while you transmit.

On the panadapter spectrum display, screen readers can read each adaptive filter's slice name, whether **AUTO** is engaged or idle, and its current audio low and high cuts. The active slice is read first when it has an adaptive filter.

#### X/RIT

- RIT on/off, zero, step buttons and Hz readout
- XIT on/off, zero, step buttons and Hz readout

#### DAX

- **DAX Ch** — Off, or a DAX audio channel. The list follows the radio's capacity (up to 8 channels).

DAX IQ channels and the WFM satellite-data demodulator are in the panadapter's overlay **DAX** flyout, not on the flag. See [DAX Virtual Audio](./dax-virtual-audio.md) and [DAX IQ Streaming](./dax-iq-streaming.md).

## Troubleshooting

### Tuning does nothing and a "LOCKED" notice appears

The slice's frequency is locked.

1. Click the **🔒** button beside the flag to unlock it.

### A control on the flag is dimmed

The slice's radio can't use that control.

1. Hover over the control; the tooltip gives the reason.

### The filter readout says AUTO

**Adaptive RX filter** is on and is fitting the passband to the signal (USB and LSB only).

1. Open the mode tab (labeled with the current mode).
2. Turn **Adaptive RX filter** off to set the filter yourself.

### ▶ (play) is grayed out

There is no recording for this slice yet.

1. Click **⏺** to record, then click it again to stop. **▶** is enabled once a recording exists.

### ST stays gray with Stereo on

No stereo pilot is being received, so the audio stays mono.

1. Check that the station broadcasts C-QUAM stereo at this time of day; many do not, or switch to mono at night.
2. Tune exactly to the carrier; the decoder follows a few tens of hertz of error, no more.
3. Widen the filter to at least ±5 kHz, and make sure the signal is strong and steady (skywave fading can drop the pilot).

### Stereo turns itself off with a status-bar message

The FlexRadio path couldn't start. The message says why:

- **C-QUAM stereo needs DAX IQ channel 1 to be free** (or **…which WFM is using**) — stop WFM, or set the DAX IQ applet or TCI to another channel.
- **C-QUAM stereo needs DAX IQ, which this radio does not provide** — use a KiwiSDR as the slice's RX antenna instead.

### The flag is a small label with no controls

The flag is collapsed.

1. Click the collapsed label to expand it again.

## See also

- [Slice Colors](./slice-colors.md)
- [Meters](./meters.md)
- [Panadapter Controls](./panadapter-controls.md)
- [Split Operation](./split-operation.md)
- [Diversity and ESC](./diversity-and-esc.md)
- [Multi-Slice Operation](./multi-slice-operation.md)
