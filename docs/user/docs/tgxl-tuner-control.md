---
title: "TGXL Tuner Control"
slug: "/tgxl-tuner-control"
description: "AetherSDR controls the 4O3A Tuner Genius XL (TGXL) through the TUN applet, including manual adjustment of the tuner's Pi-network relays."
---

> **Applies to:** All radios · the radio relay needs a FlexRadio

AetherSDR controls the 4O3A Tuner Genius XL (TGXL) through the **TUN** applet,
including manual adjustment of the tuner's Pi-network relays.

## Setup

AetherSDR can reach the TGXL two ways, and the applet shows which one it is
using with a light beside "TGXL" in its title bar. Hover over the light to read
the same in words:

| Light | Path |
|---|---|
| Green | A direct TCP connection to the tuner on port 9010 |
| Yellow | Through the FlexRadio, which relays the tuner's status and commands |
| Red | Neither is available |

Like the light in the radio's tab, it pulses about once a second while the tuner
(green) or the radio (yellow) answers, and blinks when it is red. **View → Blink
Status Indicator** turns the movement off for both.

When a TGXL is connected to your FlexRadio, the radio reports its address and
AetherSDR opens the direct connection automatically. For a tuner the radio
does not report (on another subnet, over a VPN, or with a non-Flex radio),
add it in [Peripherals](./peripherals.md) (**Add → Tuner Genius XL**) with its address.

- **Connect directly when available** (on by default, in Peripherals) controls
  the automatic direct connection. Turn it off to use only the radio's relay.
- **Access code:** if the TGXL asks for authorization, enter its code in
  Peripherals. AetherSDR sends it before any other command and saves it in the
  system keychain once the tuner accepts it. See [Peripherals](./peripherals.md) for how codes
  are stored.
- If direct authorization fails, AetherSDR falls back to the radio relay and
  the light in the applet's title bar turns yellow.

The direct connection is what adds port detail, the antenna buttons and
manual relay control. Without it the applet still works from what the radio
relays.

If an established direct connection drops, the screen reader says whether
tuner control is still available through the radio. If there is no radio relay
at the time of the drop, the announcement interrupts speech, even with the
applet hidden. If the radio later reports that the last relay has gone away,
that loss also interrupts speech. The screen reader announces recovery after
one second of stable control.

**OPERATE, STANDBY and BYPASS use the FlexRadio relay when the radio reports the tuner,**
even if a direct connection is also available.
For a TGXL added by IP alone, without a FlexRadio relay, these commands use
the ready direct connection.
On the direct path, the displayed mode follows the tuner's reported state,
not an assumed successful button press.
When the radio relays the tuner, its mode state remains authoritative; direct
state polls still provide relay and antenna details.

## Using the tuner applet

In **Settings → Configure Shortcuts... → Tuner**, assign **Tuner Genius XL
Cycle OPERATE / BYPASS / STANDBY** to use the applet's operating-state control
from the keyboard. It ships without a binding.

Docked in the applet panel, the TUN applet (title "TGXL") shows:

<img src="/img/screens/tgxl-applet.png" width="248" alt="TGXL applet. PWR and SWR bar meters at the top, then C1, L and C2 bars reading 8, 16 and 24 beside TUNE and STANDBY buttons, and a green DIRECT status at the bottom right, from before the status moved to the title bar." />

*The TGXL applet with a Tuner Genius XL connected.*

- **Fwd Power** gauge. Choose **Auto (200 / 2,000 W)** (the default) or
  **Fixed 600 W** under **Applet power scale** on the **Device** page of
  [TGXL Setup](#setting-up-a-tgxl). It changes at once, without **Apply**, and is saved.
  Fixed 600 W retains its scale at all power levels, including after reconnecting;
  its labels are 0, 200, 400 and 600 W; at narrow widths intermediate labels
  are hidden as needed to avoid overlap. Yellow starts at 400 W and red at 500 W.
  Readings and peak markers above full scale are clamped to the end of the bar.
  Auto starts at 0–200 W, changes to 0–2,000 W above
  200 W, and returns to the low scale after forward power stays below 0.5 W
  for 800 ms. This hold prevents range changes between syllables or CW elements.
  Peak and MAX do not select the range.
  The peak marker uses the tuner's own peak reading on a direct connection.
  It is hidden when that reading rounds to 0 W.
  The tuner's `max` field is still parsed, but no MAX marker is displayed until
  a physical hardware capture establishes what it means.
- **SWR** gauge. It starts at 1.0–3.0, changes to 1.0–10.0 above 3.0,
  and returns to the low scale at 1.0. Green, yellow, amber and red show
  the 1.5, 2.0 and 2.5 SWR boundaries on either scale.
  Below 5 W the bar is empty and idle readings cannot select the high range.
  A reported 1.0 still restores the low range.
  Accessible meter descriptions include the selected full scale.
- **C1**, **L** and **C2** relay bars, refreshed from both direct status polls
  and state pushes.
- **TUNE**: starts an auto-tune. While a tune runs it reads **STOP**;
  pressing it stops the tune. The tuner stays in operate.
  With a FlexRadio relay, the radio and TGXL coordinate the tuning carrier
  themselves. With a direct-only TGXL on a non-Flex radio (such as an Icom
  transceiver), turn on **Supply radio tune carrier** on the **Device** page of
  [TGXL Setup](#setting-up-a-tgxl) so pressing **TUNE** starts the radio's tune carrier at the
  configured **Tune Pwr**, waits for RF to settle, sends `autotune`, and stops
  the carrier when tuning finishes, alerts, times out, or is stopped. Pressing
  **STOP** drops the carrier at once and shows "Tune stopped". The button keeps
  reading **STOP** for a moment afterwards (up to two seconds while the tuner
  winds down), so a second click cannot start a new tune. If the
  tuner is configured for band-specific bypass on the band the radio is tuned
  to, **TUNE**
  refuses before keying and notes that band bypass must be disabled first. This
  option is off by default, changes at once without **Apply**, and is not used
  while a FlexRadio relays the tuner.
- **OPERATE**: cycles OPERATE → BYPASS → STANDBY.
- **ANT 1 / ANT 2 / ANT 3** antenna buttons, shown when a directly connected
  TGXL identifies itself as the 3-way model. Click a button to select that
  antenna; the tuner's reported selection is highlighted. With firmware
  1.2.41 or later, custom port names supplied by the tuner replace these labels.
  When no names are returned, the buttons retain their default labels. SO2R
  models do not show this row.
  While transmitting (forward power at or above 5 W, or the TGXL interlock
  cable is active), the selected antenna's button turns red.
  Identification accepts the documented `info` reply prefix even if its
  sequence number differs from the request. While the direct variant is unknown,
  radio-relayed 3-way identification enables the row. A confirmed direct SO2R
  answer overrides that fallback and hides it.

Messages from the tuner appear across the applet for as long as the tuner
shows them: after a successful tune it shows the SWR it settled on
(`Tuned SWR: 1.15:1`), and a tune that could not run says why.
Through the radio relay, **Measured SWR** reports only a fresh reading
from that tune. The relay does not report whether tuning succeeded. Pressing
**STOP** or losing the tuner cancels the reading.

Screen readers announce mode changes, measurements and successful direct tune results without
interrupting speech. Tuner warnings interrupt speech, even when the applet is
hidden or focus is elsewhere.

Meters update at about 60 Hz while transmitting and 4 Hz while receiving.

While a TGXL is present, the **TUN** indicator in the status bar shows its
state and cycles it OPERATE → BYPASS → STANDBY, like the applet's
**OPERATE** key. Click it, or Tab to it and press Return or Enter. Screen
readers announce it as a button with its state.

The status-bar TX timer counts operator transmissions, not TGXL tune carriers.
When the connected tuner reports STANDBY, a tune request does not suppress
the timer for the next operator transmission, including with a direct-only tuner.

### Popped out or on the canvas

Popped out into its own window, or placed on the [Workspace Canvas](./workspace-canvas.md), the
applet is laid out like the tuner's front panel: the two meters, a status
strip for each RF port showing what is feeding it and where it is tuned, the
C1/L/C2 relay positions as dials, and separate **STBY**, **BYP** and **TUNE**
keys. Each port displays its frequency and amateur band whenever the tuner
reports a positive frequency (whether via Flex LAN or a non-Flex CAT/CI-V band
source), shows **CAT** when tracking over CAT/CI-V and the networked FlexRadio
name only on Flex LAN tracking, and shows **BYP** on a port whose current band
is bypassed in the tuner.

The **SWR** meter has the same flat dark track as **PWR**. Color in the bar
shows the reported SWR.

## Setting up a TGXL

The gear in the title bar of the TGXL applet, left of the pop-out button, edits
the settings stored in the tuner. **TGXL Setup…** on the Tuner Genius XL page of
**Settings → Radio Setup... → Peripherals** opens the same window, which stays
open beside the main one. The tuner's settings need the direct connection. If the
tuner is reached only through the radio, the window still opens, and only
**Applet power scale** and **Supply radio tune carrier** on the **Device** page can
be changed.

- **FlexRadio** — for each port, the FlexRadio it follows, the antenna connector
  its cable is plugged into, and the PTT source. 4O3A recommends **LAN** for a
  FlexRadio.
- **CAT / CI-V** — for each port, the type, baud rate, format and CI-V address of
  a radio that is not a FlexRadio. CAT and CI-V take priority over a FlexRadio on
  the same port.
- **Links** — the Antenna Genius whose antennas the tuner follows, the Power Genius
  it takes the band from, and a LAN device for each port. The lists show what the
  tuner finds on its own network. A port uses the band from a Power Genius only when
  it has no other source.
- **Bands** — the minimal SWR the tuner aims for, and a frequency range in kHz where
  it does not tune. There is a row for each band and port or, with an Antenna Genius
  link, for each band and antenna. Apply a change to that link before you change the
  bands. If the list is empty, apply another setting first: the tuner lists its bands
  once settings have been saved to it.
- **Device** — name, display brightness, when and how far the display dims, bypassing
  the tuner while receiving, keying PTT OUT while tuning, network settings and the
  remote access code.

A 1x3 tuner has one radio port, so Port B is not shown.

**Apply** sends only the groups of settings that changed, then saves them and reads
everything back. Any setting the tuner did not keep is named. If the tuner refuses a
change, or starts transmitting or tuning, **Apply** stops there. Changes it had already
taken stay in use but are not saved, and may be lost when it is switched off. The window
says so, and **Apply** can then save them. Enter the other changes again.

A network change asks first, and may restart the tuner. If the tuner's address
changes, enter the new one on the Peripherals page. After you change the remote access
code, enter the new code there too, or the next remote connection is refused.

Firmware upgrades stay in the 4O3A Windows utility. A factory reset is done at the
tuner's front panel.

## Using manual relay control

With the direct connection active, the C1, L and C2 bars (and the dials in the
popped-out layout) are adjustable:

- **Scroll up** over a relay to increase its position by 1.
- **Scroll down** to decrease it by 1.
- The cursor changes to ↕ over an adjustable relay.

This is useful for:

- Tweaking an auto-tune result for lower SWR
- Experimenting with different matching configurations
- Matching antennas the auto-tuner struggles with

## Reference

### Relays

| Relay | Component | Range |
|-------|-----------|-------|
| C1 | Input capacitor | 0–255 |
| L | Inductor | 0–255 |
| C2 | Output capacitor | 0–255 |

### Protocol

The TGXL uses a text protocol in the same format as the SmartSDR API:

| Direction | Format |
|-----------|--------|
| TGXL → Client (greeting) | `V<version>` or, when authorization is required, `V<version> AUTH` |
| Client → TGXL | `C<seq>\|<command>\n` |
| TGXL → Client | `R<seq>\|<code>\|<body>\n` |
| TGXL → Client (push) | `S0\|state key=val ...\n` |

Authorization: `auth <code>`. Manual relay command:
`tune relay=<0\|1\|2> move=<+1\|-1>` (C1 / L / C2).
Direct mode commands: `operate set=<0|1>` (standby / operate) and
`bypass set=<0|1>` (in line / bypass).

## Troubleshooting

### A tune stops with "LOW RF POWER"

There was too little drive for the tuner to measure against.

1. On a non-Flex radio connected to the TGXL directly, make sure
   **Supply radio tune carrier** is checked on the **Device** page of
   [TGXL Setup](#setting-up-a-tgxl) (and select a mode
   where the radio supports **TUNE** — for example, non-CW modes on an
   IC-7300MK2).
2. Raise **Tune Pwr** (or exciter drive) within the TGXL's tuning limits.
3. Press **TUNE** again.

### Relay bars don't scroll

Relay control needs the direct connection.

1. Check the light beside "TGXL" is green. Yellow means AetherSDR is using
   the radio's relay.
2. Check the TGXL's row in **Settings → Radio Setup... → Peripherals**.
   **Needs attention** means a rejected code or failed connection; enter the
   code and click **Connect**.
3. Make sure AetherSDR can reach TCP port 9010 on the tuner. Over SmartLink or
   a remote link, add the tuner's reachable address in Peripherals.

### TGXL not detected

The radio is not reporting the tuner, or AetherSDR cannot reach it.

1. Verify the TGXL is connected to the radio and powered on.
2. Add it manually in Peripherals if the radio does not report it.
3. Check the logs in **Help → Support & Diagnostics...**.

### OPERATE, STANDBY or BYPASS does not change the tuner

The tuner needs either a ready direct connection or a FlexRadio relay.
If neither route is available when a control is requested, AetherSDR reports
that the command was not sent.

1. Check the light beside "TGXL" is green or yellow.
2. For a direct connection, check the TGXL's row in **Settings → Radio Setup... → Peripherals**
   and reconnect if needed.
3. If using the radio relay, connect the TGXL to your FlexRadio and connect
   AetherSDR to that radio.
4. For direct-only control, check **Help → Support & Diagnostics...** for
   `TgxlConnection: command refused:`. A nonzero reply code means the tuner
   rejected the command; the log includes its response.

## See also

- [Peripherals](./peripherals.md)
- [AetherSweep](./aethersweep.md) (automatic TGXL bypass during a sweep)
- [Amplifiers](./amplifiers.md)
