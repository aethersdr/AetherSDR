---
title: "Demo Mode"
slug: "/demo-mode"
description: "Demo mode runs the full AetherSDR interface against a built-in simulator, so you can explore the app with no radio attached."
---

Demo mode runs the full AetherSDR interface against a built-in simulator, so you can explore the app with no radio attached. It generates its own receive audio and a matching panadapter. **It cannot transmit.**

<img src="/img/screens/demo-noise-applet.png" width="248" alt="Demo Noise applet. Preset buttons birdie-hell, cw-in-noise, night-40m, noisy-qth, quiet-20m and storm sit above a list of noise sources, each with a toggle, a level slider and, for some, a second value: CW tone, Voice (speech), White / AWGN, Pink / hiss (lit), QRN crackle, Power-line, Static crash, Birdie carrier (lit), SMPS hash and Woodpecker. A Fault Injection row below has High SWR, Drop Slice, Stall Scope, Disconnect, Malformed and Clear buttons." />

*The Demo Noise applet, shown only while connected to the demo simulator.*

## Where to go next

- [Your First Session](./your-first-session.md): a guided tour you can follow on the demo.
- [DSP Noise Mitigation](./dsp-noise-mitigation.md): practise noise reduction on the Demo Noise scenes.
- [Panadapter Controls](./panadapter-controls.md): the spectrum and waterfall display.
- [Memory Channels](./memory-channels.md): stored on this computer.

## Setup

1. Open the **Connect to Radio** window (**File → Connect to Radio...**).
2. Under **Nearby radios**, the list includes **AetherSDR Demo**, labeled **"Simulator (not on the air)"**.
3. Select it and click **Connect Selected Radio**.

The demo always sorts below real radios and is never chosen over one. There is no menu item or command-line flag; you connect to it like any radio.

To hide it, untick **Show the AetherSDR demo simulator** in the Connect to Radio window. The choice is remembered.

The demo's name is its "not on the air" safety label, so it cannot be renamed.

## Using the Demo

- Demo starts with one slice and one panadapter. You can open up to four panadapters. Each view has its own spectrum and waterfall, and all views share the same slice and receive audio.
- Moving the center frequency in any view moves the other views with it so the simulated birdie and RTTY stations stay aligned. Each view keeps its own waterfall speed.
- The panadapter header, adaptive RX filter, auto-squelch, center lock and band recall work as they do on a radio.
- Simulated CW is proper Morse at 18 WPM and 700 Hz.
- In RTTY mode the demo listens as a FLEX-8400 does: lower sideband with the dial on the 2125 Hz mark. The passband is drawn around the mark and space lines, but the demo does not filter its audio. **RTTY normal** and **RTTY reversed** are test stations for the RTTY decoder, heard in RTTY mode: **RTTY normal** sends mark on the higher RF frequency and space 170 Hz below it, with the mark on the dial; **RTTY reversed** swaps the two.
- Memory channels are stored on this computer, in the bank shared with other radios that have no memory slots of their own.

### Demo Noise applet

While connected to the demo, the **Demo Noise** applet lets you build a noisy band and practise with the noise-reduction tools ([DSP Noise Mitigation](./dsp-noise-mitigation.md)).

**Presets** set up a whole scene at once: `quiet-20m`, `night-40m`, `storm`, `noisy-qth`, `birdie-hell` and `cw-in-noise`.

**Sources** each have a toggle and a level slider, and some have a second control. Hover any source for a tooltip that explains the real-world cause and what to do about it. The CW tone slider glides its pitch without clicks.

### Fault injection

The **Fault Injection** row lets you see how AetherSDR handles trouble without risking a real radio. The buttons are listed under [Reference](#reference).

## Reference

### Demo Noise sources

| Source | Extra control | What it imitates |
|--------|---------------|------------------|
| CW tone | Pitch (300–1200 Hz) | A wanted CW signal |
| Voice (speech) | | A wanted SSB voice signal |
| RTTY normal | | A made-up RTTY station (45.45 baud, 170 Hz shift) sending mark on the higher RF frequency. Switched on, it is placed on the dial; heard in RTTY mode |
| RTTY reversed | | The same station sending mark and space the other way round |
| White / AWGN | | The receiver's own thermal noise |
| Pink / hiss | | Atmospheric band noise |
| QRN crackle | Rate | Lightning static from distant storms |
| Power-line | 50 / 60 Hz | Mains buzz and its harmonics |
| Static crash | Rate | Loud crashes from a nearby storm front |
| Birdie carrier | Frequency | A steady unwanted carrier |
| SMPS hash | Pulse rate | Switch-mode power supply hash |
| Woodpecker | Pulse rate | Over-the-horizon radar |

### Fault Injection buttons

| Button | Effect |
|--------|--------|
| **High SWR** | Reports a high SWR |
| **Drop Slice** | Removes the slice and stops its audio until you reconnect |
| **Stall Scope** | Stops the spectrum stream |
| **Disconnect** | Drops the connection |
| **Malformed** | Reports an invalid frequency. The VFO stays put and the reported frequency is unknown until the next valid report. |
| **Clear** | Clears injected faults |

## Troubleshooting

### AetherSDR Demo is not in the radio list

**Show the AetherSDR demo simulator** is unticked, and the choice is remembered.

1. Open **File → Connect to Radio...**.
2. Tick **Show the AetherSDR demo simulator**.

## See also

- [Supported Radios](./supported-radios.md)
- [First Connection](./first-connection.md)
- [Your First Session](./your-first-session.md)
- [DSP Noise Mitigation](./dsp-noise-mitigation.md)
