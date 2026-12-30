---
title: "Keyboard Shortcuts"
slug: "/keyboard-shortcuts"
description: "AetherSDR has two kinds of keyboard shortcut."
---

AetherSDR has two kinds of keyboard shortcut:

- **Operating shortcuts** drive the radio: tuning, MOX, push-to-talk, AF gain, band and mode changes and so on. They are **off by default**.
- **Application shortcuts** belong to menus and windows (Minimal Mode, UI scale, Full Screen). They always work.

<img src="/img/screens/keyboard-shortcuts.png" width="1100" alt="Keyboard shortcuts editor. A full keyboard map fills the upper part of the window, with bound keys colored by category, for example T for MOX and Space for PTT in red, G for go to frequency, and the arrow keys for tuning. A color legend lists the categories. Below are Key and Action fields with Clear and Reset to Default buttons, a filter box and category selector, and a table of actions with their category, current key and default key, starting with Tune Up (1 step) on Right, and Import…, Export…, Reset All to Defaults and Close buttons." />

*The keyboard shortcuts editor. Bound keys are colored by category on the keyboard map; the table below lists every action.*

## Setup

**Settings → Keyboard Shortcuts** (a checkable item) turns operating shortcuts on or off. It is **off by default**: if the keys below do nothing, check this first.

While shortcuts are off, keys go to whatever control has focus, so Space, the arrow keys and other bound keys work normally in sliders, lists and text fields. A bound key never reaches a transmit-keying button by accident. The first time in a session that you press an operating-shortcut key that nothing else uses, the status bar shows **"Keyboard shortcuts are off"** for 10 seconds (also announced to screen readers).

With shortcuts on, AetherSDR still backs off while you type in a text field, does nothing to the radio while disconnected, and won't tune a locked slice.

A button with a bound shortcut names its key at the end of its tooltip, for example **Toggle manual transmit on or off (T)** on MOX. While shortcuts are off it reads **(T — shortcuts disabled)**. When the radio lacks the control, the key comes first and the reason follows it. Screen readers hear the same text. This covers MOX, TUNE and ATU in TX Controls, VOX in Phone, and PROC, DAX and MON in Phone/CW; a button whose action has no key keeps its usual tooltip, and a key you change in the editor shows at once.

## Using keyboard shortcuts

### Changing shortcuts

**Settings → Configure Shortcuts...** opens the editor:

1. Click a key on the on-screen keyboard map.
2. Pick the action for that key. If the key is already in use, AetherSDR asks before reassigning it; **Reassign** moves the key, **Cancel** keeps it where it was.
3. **Clear** removes the selected key's action; **Reset to Default** restores one shortcut; **Reset All to Defaults** starts over after you confirm with **Reset All** (Return and Esc cancel).

Close the editor with **Close**, the round button in its top-right corner, Esc, or Ctrl+W (Cmd+W on macOS). Drag any empty part of it to move it, or an edge to resize it.

The editor works one key at a time, so it is easiest for single-key bindings. Cleared bindings stay cleared after a restart.

The keyboard map announces the two **WIN** keys as **Left Super** and **Right Super**. These names also appear in saved shortcuts and CSV files. If a WIN shortcut shows garbled text, assign it again. On Windows, a WIN key with a shortcut runs its action instead of opening the Start menu.

### Backing up and copying shortcuts

**Export...** saves your whole shortcut setup as a CSV file (`AetherSDR_Shortcuts_<timestamp>_v<version>.csv`); **Import...** applies one, for example on another computer.

- An older release imports the actions it knows and reports newer ones as skipped. Keep the original file: the skipped rows are still there when you go back to a newer release.
- Actions you never customized adopt the importing release's defaults; customized and deliberately cleared bindings come across exactly.
- If an imported shortcut takes a key you had bound to a different action, your local binding is cleared and reported. Use **Reset to Default** to restore it.
- A malformed file is rejected before anything changes.

### Minimal Mode

**Minimal Mode** (Ctrl+Shift+M, or **View → Minimal Mode**) shrinks the main window to a narrow strip holding the applet panel. The panadapters are hidden and their rendering paused (floating panadapters stay open), the status bar and menus are hidden, and the title bar keeps only the active radio tab and status badges. Press Ctrl+Shift+M again, or the title bar's maximize button, to return. Minimal Mode is also a bindable action for controllers. The Mini-Pan applet (see [Panadapter Controls](./panadapter-controls.md)) is useful here because it shows a narrow spectrum without a full panadapter.

<img src="/img/screens/minimal-mode.png" width="260" alt="AetherSDR in Minimal Mode, a narrow window holding a compact radio tab and the applet column: the button bar, S-Meter, RX Controls, TX Controls, Phone and Phone/CW." />

*Minimal Mode: the window shrinks to the applet column.*

> **Upgrading from an older version:** Minimal Mode was Ctrl+M on Windows. It is now Ctrl+Shift+M everywhere, so Cmd+M is free for Minimize on macOS.

## Reference

### Default operating shortcuts

| Key | Action |
|-----|--------|
| **Right / Left** | Tune up / down 1 step |
| **Shift+Right / Shift+Left** | Tune up / down 10 steps |
| **G** | Go to frequency entry on the active slice |
| **T** | Toggle MOX |
| **Space** | Push-to-talk while held |
| **Up / Down** | AF gain up / down |
| **M** | Mute toggle |
| **]** / **[** | Step size up / down |
| **L** | Tune lock toggle |

#### Push-to-talk hold

**PTT (Hold)** keys the transmitter while its key is held and un-keys when you let go. It follows whatever key you bind it to (Space by default). Releasing the key always un-keys, and the transmitter also un-keys if AetherSDR loses keyboard focus or a modifier is released mid-hold.

### Actions you can assign

The editor lists many more actions that ship **unbound**. They are grouped by category:

| Category | Examples |
|----------|----------|
| Frequency | Tune up/down 1, 10 or 100 steps, Tune up/down 1 MHz, Go to Frequency |
| Tuning | Step size, Tune Lock, **Center Lock Active Slice** |
| Slice | Next / Previous Slice, Select Slice A–H, Copy Slice A to B / B to A, Swap Slices A and B, New Slice, Close Active Slice, Make Active Slice TX, Cycle TX Slice, Split Toggle, Split Up 1 kHz / 5 kHz / 10 kHz, RX Antenna 1–4 and Next RX Antenna, Diversity RX |
| Band | Band jumps (160 m to 2 m), Band Up / Down, Band Stack Up / Down (the bookmarks in the current band, wrapping) |
| Mode | USB, LSB, CW, CWL, AM, SAM, FM, NFM, DFM, DIGU, DIGL, RTTY, RAD2; Mode Up / Down; RTTY Decoder |
| Audio | Master Volume Up / Down (±5 from the level of the path you are hearing, auto-repeat), Master Mute, Mute All Slices, Squelch, Binaural RX |
| AGC | AGC mode cycle, AGC-T up/down, RF Gain up/down |
| DSP | NB, NR, NRL, NRS, RNN, NRF, ANF, APF, WNB, NR2, NR4, RN2, DFNR, NNR, MNR, BNR, NR Cycle, TNF global toggle; NB / NR / ANF / APF / WNB Level Up / Down |
| Filter | Filter Widen / Narrow (±100 Hz, in the right direction for the mode), Filter Width 100 Hz / 250 Hz / 400 Hz / 3 kHz |
| RIT/XIT | RIT and XIT toggles, RIT / XIT Offset Up / Down (10 Hz) |
| CW | Speed ±5 WPM, iambic on/off and A/B, CW Keyer: Iambic A / Iambic B / Straight Key, break-in, sidetone, swap paddles, CWL offset, CW Decoder, Macro F1–F12 (the CWX macro in CW, the voice keyer slot in phone, as the F-keys do), Stop CWX / Macros, Show/Hide CWX Panel |
| TX | TUNE, Two-Tone Tune, ATU Start, ATU Bypass, ATU Memories, VOX, speech processor, TX monitor, DAX TX, RF Power and Mic Level Up / Down, TX Antenna 1–4 and Next TX Antenna, ACC TX / TX1 / TX2 / TX3 output |
| EQ | RX EQ and TX EQ toggles |
| Antenna | Antenna Genius ports A and B, select antenna 1–8, cycle antennas or toggle AUTO |
| Amplifier | Power Genius XL, toggle OPERATE / STANDBY |
| Tuner | Tuner Genius XL, cycle OPERATE / BYPASS / STANDBY |
| Display | Minimal Mode, Panadapter Zoom In/Out, Band Zoom, Segment Zoom, Select Panadapter 1–8 (in the order they appear on screen), Add / Close Panadapter, Panadapter Span 5–200 kHz, Recall Memory 1–10, Next / Previous Memory, Open Memories, Load Global Profile 1–5, Open SpotHub, Open AetherMap, Open AetherModem, Band Plan Toggle |

The full list, with each action's ID, is on [Default Keyboard Shortcuts](./generated/default-shortcuts.md).

An action that can't run shows "*name* is not available right now" in the status bar, and a screen reader announces it, instead of doing nothing: for example, Make Active Slice TX on a receive-only radio, Select Slice C with two slices open, or Band Stack Up with no bookmarks saved. Actions that key the transmitter (macros, ATU Bypass, MOX, TUNE) go through the same transmit checks as the on-screen buttons. While you transmit, actions that change the transmit setup (TX antenna, TX outputs, Make Active Slice TX, Load Global Profile) are refused; RF Power and Mic Level still work.

**Monitor TX (Hold)** listens on a split's transmit frequency while held. It is unbound by default; see [Split Operation](./split-operation.md).

Band and segment zoom do nothing on radios that can't do them. CWX and DVK F1–F12 keys follow the active slice's mode, so only the matching panel responds (see [CWX Panel](./cwx-panel.md) and [DVK Panel](./dvk-panel.md)). The same actions are available to MIDI, FlexControl and other controllers; see [MIDI Controller Mapping](./midi-controller-mapping.md) and [USB Control Surfaces](./usb-control-surfaces.md).

### Application shortcuts

These work whether or not operating shortcuts are on:

| Key | Action |
|-----|--------|
| **Ctrl+Shift+M** | Toggle Minimal Mode (every platform) |
| **Ctrl+=** / **Ctrl+-** / **Ctrl+0** | UI scale up / down / reset to 100 % |
| **Ctrl+F** | FPS Meters |
| **Ctrl+Shift+F** | Frameless Window |
| **Ctrl+Shift+S** | Pop out the applet panel |
| **Ctrl+Shift+L** | Callsign Lookup |
| **F11** (Windows/Linux), **Cmd+Ctrl+F** (macOS) | Full Screen |
| **Cmd+M** (macOS) | Minimize; no default elsewhere |

The Full Screen and Minimize keys can be rebound in Configure Shortcuts, and they also work in secondary windows and while a text field or slider has focus. On macOS, Ctrl in these shortcuts is the Command key.

## Troubleshooting

### The shortcut keys do nothing

Operating shortcuts are off, which is the default. A notice above the status bar says **"Keyboard shortcuts are off"** the first time you press one. The status controls stay in place.

1. Turn on **Settings → Keyboard Shortcuts**.
2. Press the key again.

### A key works in one place but not another

A text field has focus, so AetherSDR leaves the key to it.

1. Click the panadapter (or anywhere outside the text field) and press the key again.

### The tuning keys don't move the slice

The slice is tune-locked, or no radio is connected.

1. Press **L** (Tune lock toggle), or click the 🔒 button beside the VFO flag, to unlock the slice.
2. Check that a radio is connected; operating shortcuts do nothing to the radio while disconnected.

### An import took one of my keys

The imported file bound that key to a different action, so your local binding was cleared and reported.

1. Open **Settings → Configure Shortcuts...**.
2. Select the action and choose **Reset to Default**, or bind it to another key.

## See also

- [Menu Reference](./menu-reference.md)
- [Accessibility](./accessibility.md)
- [MIDI Controller Mapping](./midi-controller-mapping.md)
- [USB Control Surfaces](./usb-control-surfaces.md)
- [Split Operation](./split-operation.md)
