---
title: "Meters"
slug: "/meters"
description: "AetherSDR has several ways to read signal strength, power, SWR and the radio's health: the S-Meter applet, a meter on every VFO flag, a cross-needle power/SWR meter, Radio Vitals, Antenna Health, and hover readouts on the transmit gauges."
---

AetherSDR has several ways to read signal strength, power, SWR and the radio's health: the S-Meter applet, a meter on every VFO flag, a cross-needle power/SWR meter, Radio Vitals, Antenna Health, and hover readouts on the transmit gauges. Most meter applets live in the **Metering** group of the applet button bar.

| Applet button | Title | What it shows |
|---------------|-------|---------------|
| **VU** | S-Meter | Analog S-meter that switches to a transmit meter while you transmit |
| **PWR** | Power & SWR | Cross-needle forward/reflected power meter |
| **MTR** | Radio Vitals | PA temperature, supply voltage, fan speed |
| **HLTH** | Antenna Health | SWR and power trend with a health score (in *Antennas & Switching*) |
| **LP100** | LP-100A Meter | TelePost LP-100A wattmeter readings (see [Peripherals](./peripherals.md)) |
| **LP500** | LP-500/700 Meter | TelePost LP-500 or LP-700 station monitor readings (see [Peripherals](./peripherals.md)) |

To add an applet to the bar or move it into the favorites row, right-click the button bar and choose **Customize Button Bar** (see [Panadapter Controls](./panadapter-controls.md)).

## Using the meters

Use **Tab** to focus a horizontal gauge in the transmit, peripheral or Radio
Vitals applet. A screen reader can read the gauge's current value and will
receive updates while the gauge has focus.

### S-Meter applet (VU)

An analog needle meter in the applet panel. While receiving it shows the selected receive meter; while transmitting it switches to the selected transmit meter.

Right-click the meter for its options:

<img src="/img/screens/smeter-applet-menu.png" width="165" alt="S-Meter context menu with sections Face theme (Aether default ticked, Classic warm, Dark-room uplight, Graphite dark), TX Select (Power ticked, SWR, Level, Compression), RX Select (S-Meter ticked, S-Meter Peak), Peak Hold (Enabled), Decay speed (Fast, Medium ticked, Slow) and Reset Peak Hold." />

*The S-Meter applet's right-click menu.*

| Section | Choices |
|---------|---------|
| **Face theme** | Aether default (default), Classic warm, Dark-room uplight, Graphite dark |
| **TX Select** | Power, SWR, Level, Compression |
| **RX Select** | S-Meter, S-Meter Peak |
| **Peak Hold** | Enabled (off by default) |
| **Decay speed** | Fast, Medium (default), Slow |
| **Reset Peak Hold** | Clears the held peak |

### Meter on the VFO flag (S-Meter and SmartMTR)

Every VFO flag has a meter strip under the frequency. **Click the strip** to open a selector with two views:

<img src="/img/screens/smartmtr-flag.png" width="316" alt="VFO flag showing the SmartMTR bar meter under the frequency, with a scale from 1 to 9 and +20, +40 and +60, and a red bar for the current signal level." />

*The VFO flag with SmartMTR selected: a bar meter with an S-unit and dB-over-S9 scale.*

- **S-Meter** — the classic bar with S1–S9 and +20/+40/+60 markings.
- **SmartMTR** — a bar with analog-style needle ballistics and these extra options:

| Option | Choices |
|--------|---------|
| **Show extremes** | Draws sliding-window minimum and maximum markers |
| **Extremes speed** | Slow, Medium, Fast (needs Show extremes) |
| **Show values** | None, Signal, Extremes |
| **TX meter** | None, Mic Level, SWR, Power, Compression — shown while transmitting (MOX, PTT or VOX) |
| **Show meter type** | Labels the TX meter with which quantity it is showing |

The choice applies to every flag and is remembered. See [VFO Widget](./vfo-widget.md).

### Power & SWR cross-needle meter (PWR)

A classic cross-needle wattmeter: separate **forward** and **reflected** needles, with printed SWR curves (1.1, 1.2, 1.3, 1.4, 1.5, 1.7, 2, 2.5, 3, 4, 8, ∞). Read SWR where the needles cross. The applet is off by default; open it from the **PWR** button.

<img src="/img/screens/pwr-cross-needle.png" width="248" alt="Power &amp; SWR applet: an analogue cross-needle meter face in amber, with a FORWARD power scale on the left, a REFLECTED power scale on the right and curved SWR lines where the needles cross, labeled SWR at the bottom. Both needles rest at zero." />

*The Power & SWR cross-needle meter.*

- **Range** follows the power you transmit, like the range switch on a hardware meter. The ranges run 20, 40, 100, 200, 400, 600 W, 1 kW and 2 kW forward (one fifth of that reflected), and the scales and the **RANGE** legend in the top-right corner always print the watts for the range in use. The meter moves up a range as soon as either needle nears full scale, and back down after about 1.5 seconds of steady lower power, so the needles cross high enough on the face to read the SWR. Forward power takes the meter no higher than the range that fits your radio's maximum power (200 W for a 100 W radio, 600 W for a 500 W radio). When an amplifier's own output feeds the meter, that range fits the amplifier instead: 600 W for a KPA500, 2 kW for a PGXL in OPERATE. Into a poor match the reflected needle can take the meter above that range, up to 2 kW, so it never rests on its end stop and the needles cross on the SWR the antenna presents. Before the first transmission after AetherSDR starts, the meter shows the range that fits your radio's maximum power. Between transmissions it keeps the range it last used.
- Below about 7 W the forward needle sits low even on the 20 W range, so a very low SWR (around 1.35 and below) can cross under the dark band at the bottom of the face. Use the **SWR** gauge in TX Controls for low-power SWR readings.
- Pop it out from its title bar to get a floating meter window; the window can be shrunk down to a compact size.

Right-click the meter:

| Section | Choices |
|---------|---------|
| **Face theme** | Classic warm, Dark-room uplight (default), Graphite dark |
| **Display** | **Show Range** (on by default) |

The geometry behind the curves is documented in [docs/cross-needle-meter-math.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/cross-needle-meter-math.md).

### Radio Vitals (MTR)

Gauges for the radio's hardware: **PA Temp**, **Supply Voltage** and **Main Fan**, each with its live value printed on the gauge. The **°C / °F** button in the "Radio Hardware" header switches the temperature unit and is remembered. On radios that report PA current, that gauge reads **PA Current** instead and the °C/°F button is hidden.

While connected to a radio without supply-voltage telemetry, **Supply Voltage** stays visible and dimmed. Its tooltip and screen-reader description say "This radio does not report its supply voltage." Radios that report supply voltage show the live reading; disconnecting clears the previous radio's reading.

<img src="/img/screens/radio-vitals.png" width="248" alt="Radio Vitals applet headed Radio Hardware, with a °C unit button. Three bar gauges read the PA temperature, about 20°C on a 0 to 120 scale, the supply voltage, about 13.7 V on a 10.5 to 15 scale, and the fan speed, about 1100 rpm on a 0 to 3k scale." />

*The Radio Vitals applet on a FLEX-8600: PA temperature, supply voltage and fan speed.*

### Antenna Health (HLTH)

A scrolling trend of **SWR**, **RL** (return loss, computed from SWR) and **PWR** (smoothed forward power) while you transmit, with incident markers.

When **SRC** reads **RAD**, **HLTH** uses a separate power trend to track
activity. Brief dips around 0.75 W can leave the trend active. Only fresh
forward-power readings at or above 0.75 W qualify a new SWR sample for a
warning. The **RF Pwr** gauge in [TX Controls](./tx-controls.md) can move
faster than the **PWR** trend.

<img src="/img/screens/antenna-health.png" width="248" alt="Antenna Health applet. A green OK badge, SRC TUN and a score of 100 sit at the top. Below, a chart has three flat trend lanes labeled SWR, RL and PWR, and a footer reads SWR 1.00, RL 45dB, PWR 1.00 W and VAR 0.00." />

*The Antenna Health applet on receive: the trend lines fill in when you transmit.*

- A **0–100 health score** combines SWR, return loss, variance and power sag.
- The state reads **IDLE**, **RF IDLE**, **OK**, **WATCH** or **GROUND?**. **VAR** is the recent SWR spread; a wide spread can point to grounding or counterpoise problems.
- **SRC** shows where the reading comes from: **AMP** (Power Genius XL), **TUN** (Tuner Genius XL) or **RAD** (the radio), whichever is freshest.
- Click the graph to pause or resume it.

See also [AetherSweep](./aethersweep.md) for an SWR sweep across the band.

### Hover readouts on the transmit gauges

Hover over the TX applet's **RF Pwr** or **SWR** gauge, or the P/CW applet's mic **Level**, **Compression** or **ALC** gauge, to get a small badge with the exact value (for example `12 W` or `1.12:1`). It updates live, only one shows at a time, and it disappears about half a second after the pointer leaves. See [TX Controls](./tx-controls.md).

## Known issues

- The cross-needle **PWR** meter can read a different SWR from the TX applet's SWR gauge and from external meters ([#4436](https://github.com/aethersdr/AetherSDR/issues/4436)).
- **Antenna Health** can show flat lines and no SWR or power during TUNE with a Tuner Genius XL in line ([#4511](https://github.com/aethersdr/AetherSDR/issues/4511)).
- The S-Meter applet can't be dragged to a new place in the applet panel; it stays at the top ([#4347](https://github.com/aethersdr/AetherSDR/issues/4347)).

## Troubleshooting

### A meter applet isn't in the button bar

The button is in the drawer or has been hidden. Buttons for accessories appear only when that hardware is present.

1. Click the **▼** drawer button in the button bar and look for it there.
2. If it isn't there either, right-click the button bar, choose **Customize Button Bar** and turn the button on.

### The S-Meter needle holds a high reading

**Peak Hold** is on.

1. Right-click the S-Meter and choose **Reset Peak Hold**, or untick **Peak Hold** to turn it off.

### The Antenna Health graph has stopped scrolling

The graph is paused. Clicking it pauses or resumes it.

1. Click the graph once to resume it.

## See also

- [VFO Widget](./vfo-widget.md) (the per-flag meter)
- [TX Controls](./tx-controls.md) (transmit gauges)
- [Amplifiers](./amplifiers.md) (amplifier power and status meters)
- [Peripherals](./peripherals.md) (LP-100A and other external meters)
- [AetherSweep](./aethersweep.md)
- [Cross-needle meter maths](https://github.com/aethersdr/AetherSDR/blob/main/docs/cross-needle-meter-math.md)
