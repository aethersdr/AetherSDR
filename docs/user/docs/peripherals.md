---
title: "Peripherals"
slug: "/peripherals"
description: "the station accessories it talks to directly, over the network or a serial port, rather than through the radio."
---

> **Applies to:** All radios · the TGXL and PGXL radio relay, and the PGXL applet, need a FlexRadio

**Settings → Radio Setup... → Peripherals** is where AetherSDR is told about
the station accessories it talks to directly, over the network or a serial
port, rather than through the radio. It covers the 4O3A Tuner Genius XL
(TGXL), Power Genius XL (PGXL) and Antenna Genius (AG), the ShackSwitch, ACOM,
SPE Expert, VK3AMP, Elecraft KPA1500 and RF-KIT amplifiers, the Elecraft KAT500 tuner, and the TelePost LP-100A
wattmeter.

Each device has its own applet once it is connected. Those are described on
[TGXL Tuner Control](./tgxl-tuner-control.md), [Amplifiers](./amplifiers.md) and [ShackSwitch](./shackswitch.md); the PGXL and
Antenna Genius applets are covered below. The Green Heron Everyware switch is
set up from its own applet instead (see [Green Heron Everyware](./green-heron-everyware.md)).

## Setup

Open **Settings → Radio Setup...** (on macOS, **AetherSDR → Preferences...**)
and pick **Peripherals** under CONTROLLERS & HARDWARE.

### Layout

The **Devices** list sits on the left and the selected device's settings on
the right. Each row shows the device name, its address, and where its data is
coming from:

<img src="/img/screens/radio-setup-peripherals.png" width="679" alt="Peripherals page. The Devices list is empty, with Add and a dimmed Remove button below it, a Reconnect automatically checkbox and a Connection Help button. The right side reads No peripherals added. Choose Add to configure a device." />

*Radio Setup, Peripherals page, before any device is added.*

<img src="/img/screens/radio-setup-peripherals-add.png" width="180" alt="Peripherals Add menu: Tuner Genius XL, Power Genius XL, Antenna Genius, ShackSwitch, ACOM Amplifier, SPE Expert Amplifier, VK3AMP Amplifier, Elecraft KPA1500 and LP-100A Meter." />

*The Add menu on the Peripherals page: every device type AetherSDR can configure.*

| Word | Meaning |
|---|---|
| `● DIRECT` | Connected directly to the device (green dot) |
| `● RADIO` | Not connected directly, but the radio relays the device (TGXL and PGXL only; yellow dot) |
| `● OFFLINE` | No connection (orange dot) |
| `Connecting…` | A connection attempt is in progress |

The TGXL, PGXL and Antenna Genius applets show a light in their title bars
instead. A device that
needs you (a rejected code, a failed connection, a keychain problem) also
shows **Needs attention**. The detail page repeats the state in a status line
that is always visible.

If a direct PGXL or TGXL connection drops, a screen reader announces whether
control remains available through the radio. The announcement interrupts
speech only when the device is offline. A radio report that the last relay
has gone away also interrupts speech. Once control returns and stays available
for one second, the screen reader announces the restored connection.

**Connection Help** at the bottom of the list explains local and remote
(VPN, SmartLink) connections in a few lines.

### Adding a device

1. Click **Add** and pick a device type. A type already in the list stays in
   the menu, grayed, marked "(already added)".
2. Add only creates the entry and selects it. Nothing connects yet.
3. Enter the address (and port, or serial port) and click **Connect**.

The list persists across restarts. Disconnect before changing a device's
address or port; the fields are locked while it is connected.

A TGXL or PGXL that the radio reports, and that is waiting for an access code,
can appear as a temporary row so you can enter the code. Retrying it at its
reported address does not save that address as a manual target; editing the
address or port does.

Serial-capable devices have a **Connection Type** choice, an
**Address/Serial Port** field, **TCP Port/Speed**, and **Refresh Serial
Ports**. The ShackSwitch page has a **⚙ Web UI** button that opens the
device's own web interface. Connection defaults for every device type are
under [Reference](#reference).


The **Elecraft KXPA100** page combines amplifier and optional tuner controls. Click **Use with current radio** to associate it explicitly; this enables its VU/PWR metering and applet frequency context for that radio. TX Controls remains radio-side. The **Advanced** section provides antenna configuration, native backup/restore, faults and memory tools. See [KXPA100 Amplifier and Tuner](./kxpa100-amplifier-control.md).

### Connecting automatically

TGXL, PGXL, Antenna Genius and ShackSwitch each have a toggle, **on by
default**:

- **Connect directly when available** (TGXL, PGXL). Off, the device is
  controlled through the radio's relay whenever the radio offers one, and the
  light in its applet's title bar is yellow. A live direct session carries on until it drops.
- **Connect automatically** (Antenna Genius, ShackSwitch). These have no
  relay, so off leaves the device offline until you click **Connect**.

With the toggle off, nothing connects that device by itself: not startup, not
discovery, not the radio reporting it, and not a reconnect after a drop.
**Connect** always works and does not change the toggle. To stop a discovered
device from connecting, keep its row and turn the toggle off.

**Reconnect automatically** on the same page retries every peripheral after a
connection drops. (The VK3AMP reads this setting only at startup.)

### Access codes (AUTH)

A TGXL, PGXL or Antenna Genius can require an access code before it accepts a
direct connection. When the device's greeting asks for `AUTH`, AetherSDR sends
the code from the **Auth. Code** field and holds all other commands until the
device accepts it.

- An accepted code is saved in the system keychain. It is bound to how you
  named the device: a literal IP address binds it to that IP and port; a host
  name (for example a DDNS name) binds it to the lower-cased name and port, so
  a changing home IP behind the name does not lose it. Only save a code for a
  name you control.
- Leave the field blank to reuse the saved code for that address. A new code
  replaces the saved one only after the device accepts it.
- Builds without keychain support keep the code for the session only
  ("Code for this session only").
- The code is hidden unless you click **Show**, is concealed again when you
  change page, and is kept out of logs, the automation bridge and widget
  grabs. **Clear Code** deletes the saved code.
- After repeated failures with a saved code, the device is blocked:
  "Authorization blocked; enter a code and click Connect to retry".
- If direct authentication fails, a TGXL or PGXL falls back to the radio
  relay. Its applet shows which path it is on.

Antenna Genius and ShackSwitch share one credential slot.

### Removing a device

**Remove** asks for confirmation first. Confirming disconnects the device,
clears its saved connection settings and its stored code, and returns its
toggle to the default. Remove does not stop discovery: a device the radio or
the network reports may connect again, unless you keep its row with the toggle
off.

For a device with a saved code, Setup waits for the keychain to confirm the
deletion and blocks every reconnect of that device meanwhile. If the keychain
does not answer within 15 seconds, Setup reports the deletion as unconfirmed;
close and reopen Setup to retry. If the keychain refuses, the row stays and
says "Saved code remains in keychain; retry Remove".

The full outcome table is in
[docs/peripherals-settings-ui.md](https://github.com/aethersdr/AetherSDR/blob/main/docs/peripherals-settings-ui.md).

## Using the PGXL applet (AMP)

The **AMP** applet (title "PGXL", Amplifiers category) appears when the radio
reports a Power Genius XL.

In **Settings → Configure Shortcuts... → Amplifier**, assign **Power Genius XL
Toggle OPERATE / STANDBY** to use the applet's operate control from the
keyboard. It ships without a binding.

Docked in the applet panel it is a compact tile:

- **PWR**, **SWR** and **Id** (drain current, read from the radio's `ID`
  meter) bar gauges, plus a drive readout from the radio's `DRV` meter.
- **PA** and **HL** (Harmonic Load) heatsink temperatures. Click either to
  switch between °C and °F.
- **Vac** (mains) and **Vdd** (drain) voltages. `Vdd` reads `0.0 V` most of
  the time the amplifier is idle: it keeps its drain rail down until it
  enters operate. A dash means there is no direct connection.
- One row with **MEffA**, the **Fan** pull-down (STANDARD / CONTEST /
  BROADCAST) and **OPERATE**, above a fixed 2×2 grid of PA/HL and Vac/Vdd.

The light to the right of the applet's name shows how AetherSDR reaches the
amplifier. Hover over it for the same in words.

| Light | Meaning |
|---|---|
| Green, pulsing | Connected directly; it pulses as the amplifier answers |
| Yellow, pulsing | Relayed through the radio; it pulses as the radio answers |
| Red, blinking | The amplifier cannot be reached; steady while the radio is disconnected |

A green or yellow light that stops pulsing means the replies have stopped.
**View → Blink Status Indicator** turns the pulsing and blinking off here and in
the radio tab; the color stays.

Popped out, or placed on the [Workspace Canvas](./workspace-canvas.md), the applet lays itself out
like the amplifier's front panel: larger meters, a status strip for each RF
port showing its band, bias profile and the radio feeding it, **STBY** and
**MEffA** keys, and a fan key that cycles `S` / `C` / `B`. The port carrying
transmit is outlined. In standby a single banner replaces both strips. A port with no band
reads `N/A`, meaning nothing is driving it.

The **SWR** meter has the same flat dark track as **PWR** and **DRV**.
With no forward power, the SWR track stays empty; color in the bar shows
the measured SWR while power is flowing.

The fan control, MEffA, port detail and the voltages need the **direct**
connection. Over the radio relay the applet still shows power, SWR, Id and the
operate state. Meters update at about 60 Hz while transmitting and 4 Hz while
receiving.

**MEffA** is the amplifier's Maximum Efficiency Algorithm: lit while it is
optimizing, shown in a standby style while the PA idles in class AAB.

While a PGXL is present, the **AMP** indicator in the status bar shows its
state and switches it between OPERATE and STANDBY. Click it, or Tab to it and
press Return or Enter. Screen readers announce it as a button with its
state.

Screen readers announce PGXL standby, operating and transmitting states
after they stay steady for half a second. Short CW transmissions stay quiet.
New protection messages interrupt speech even when the applet is closed.
The same fault stays quiet until a stable return to normal operation or
standby has been announced.

## Setting up a Power Genius XL

**PGXL Setup…** on the Power Genius XL page of **Settings → Radio Setup... →
Peripherals** edits the settings stored in the amplifier. The gear in the title
bar of the PGXL applet, left of the pop-out button, opens the same window. Both
need the **direct** connection, and the window stays open beside the main one.

- **Network** — device name, IP address or DHCP, and the remote access code.
- **CAT / CI-V** — for a radio on a port that is not a FlexRadio: its type,
  serial settings and CI-V address. The list has Elecraft 1, Icom and Kenwood 2.
  Set any other type in 4O3A's utility; this window then shows and keeps it.
- **FlexRadio** — the FlexRadio each port follows, the radio antenna connector
  wired to that port, and its PTT source. The serial number list offers the
  FlexRadios found on your network; you can also type one.
- **Other** — status LED intensity, fan profile and MEffA. The applet changes the
  fan profile and MEffA only until the amplifier restarts; saving here keeps
  them. With nothing else changed, saving stores the ones in use now.

**Apply and Restart…** asks first, then sends the settings and has the amplifier
store them, which restarts it; it comes back in STANDBY. When it reconnects, the
window reads the settings again and names any that were not kept. If it stays
disconnected, click **Connect** on its Peripherals page. If you close the window
during a save, it closes once the save is sent, without that check. If a change
is refused, or the radio or amplifier starts transmitting, nothing is stored,
but the amplifier may hold changes it had already accepted until it restarts.

After you change the remote access code, enter the new code on the Peripherals
page too, or the next remote connection is refused.

On a 3WAY amplifier, set which antennas each band may use in 4O3A's utility.
Firmware upgrades and the usage chart are there too.

## Using the Antenna Genius applet (AG)

The **AG** applet (Antennas & Switching) controls a 4O3A Antenna Genius.

- It connects to the first Antenna Genius discovered on the LAN. To choose
  another, open the Antenna Genius page of [Setup](#setup) (add the device first
  if it is not listed), disconnect, pick the unit under **Found on network** and
  click **Connect**. A unit not in use leaves the list after about 30 seconds
  without an announcement. To reach one that discovery cannot see (remote,
  VPN), enter its address there. Remote devices usually need an access code; see
  [Access codes](#access-codes-auth).
- The light beside the name in the title bar shows the connection: green when
  AetherSDR is connected directly to the Antenna Genius, red when it is not. The
  green light pulses each time the device answers. The red light blinks, except
  after you click **Disconnect**. Turn off **View → Blink Status Indicator** to
  hold it steady. Point at the light to read the state.
- If the Antenna Genius stops answering, AetherSDR closes the connection after
  about 5 seconds. It then reconnects if **Reconnect automatically** is on.
- The tiles at the top show, for ports **A** and **B**, what the port follows
  (for example **FLEX**) and its band. Click the upper tile to choose what steers
  the port's band: **AUTO** (the device detects it), **FLEX**, **BCD**, **P2P** or
  **MANUAL**, which stays on the band shown. With **MANUAL**, click the band tile
  below to choose another band. Neither can change while the port transmits.
- When the device has no band for Port A, for example with **MANUAL** and
  **None**, the tile shows the radio's band. AetherSDR then recalls Port A's
  antennas by that band. If Port B is already on that band, choosing **MANUAL**
  sets Port A to **None** instead, so that both ports are not on one band.
- The band tile turns red while the port
  transmits, and shows **INHIBIT** when the device keeps the port from
  transmitting, for example because both ports are on one band.
- Below is a row per antenna. Click **A** or **B** beside a name to select that
  antenna for the port. The name is green while Port A uses it, blue for Port B
  and outlined in red while it transmits.
- An antenna with no **Transmit** and no **Receive** band is hidden until you give
  it one in [AG Setup](#setting-up-an-antenna-genius), unless a port is using it.
- A dot under a button marks transmit: hollow if the antenna may transmit on the
  port's band, filled if it is the port's transmit antenna.
- By default a click sets the RX antenna, and also TX when the antenna has TX
  permission on the current band. Click the selected antenna again to clear both
  selections for the session; that deselection is not recalled when returning to
  the band.
- Turn on **Split RX/TX**, at the bottom, to halve each button: **RX** on the
  left, **TX** on the right. This lets a receive-only antenna stay selected while
  transmission uses a different, transmit-permitted antenna. Click a selected
  half again to deselect only that direction. A deselection in Split mode is
  recalled for that direction and band.
- Port B is hidden on a single-port device.
- A new TX antenna can be selected only when the port's band is known and the
  antenna is permitted for TX on that band. If the band is unknown, the
  default buttons change RX without changing the current TX antenna.
- An antenna held by the other radio port is dimmed and cannot be selected.
  In split mode, antennas not permitted for the relevant direction on the
  current band are disabled. The default buttons dim antennas without RX
  permission but stay clickable. RX and TX choices are recalled
  independently per band.
- Antenna changes are refused while the port reports `tx=1`; a status line
  briefly displays **Antenna can't change while transmitting.**
- If initial antenna or port status is incomplete, the applet retries and
  skips the initial recall. It retries up to three times, five seconds apart;
  after that, the status line asks you to reconnect. Until port status arrives,
  selections that cannot be checked against the other port are blocked.
- The **Toggle AUTO** shortcuts turn the device's detection of a port's band
  source on or off. With detection off and no other source chosen, the top tile
  shows **AUTO (off)**.
- Screen readers can identify the antenna controls by port. While the applet
  is visible, connection changes, connection errors and changes to a port's
  band or selected antenna are announced.

In **Settings → Configure Shortcuts... → Antenna**, you can bind antenna
numbers 1–8, **Cycle Antenna** and **Toggle AUTO** for each port. Cycle follows
the applet's antenna order, skips disabled buttons and wraps. In **Split RX/TX**,
the selection and cycle shortcuts change RX only. Pressing a shortcut for
the current antenna keeps it selected. Port B shortcuts require a two-port
device. All of these shortcuts ship without bindings.

## Setting up an Antenna Genius

**AG Setup…** on the Antenna Genius page of **Settings → Radio Setup... →
Peripherals** edits the settings stored in the device. The gear in the title bar
of the Antenna Genius applet, left of the pop-out button, opens the same window.
Both work while the Antenna Genius is connected, and the window stays open beside
the main one.

- **Antennas** — names, and the bands each antenna may use for **Transmit**,
  **Receive** and **In-band**. An antenna with no transmit permission on a band
  cannot be selected for transmit there. The table lists bands by frequency
  and leaves out custom bands with no frequency range on **Bands**.
- **Bands** — band names and edges, used when a FlexRadio is the band source.
- **Radio Ports** — each port's band source, and the FlexRadio, antenna
  connector and PTT source it follows.
- **Outputs** — output groups and outputs, for an Antenna Genius with an output
  module.
- **Device** — the units you can connect to, name, stacking and network settings.
  **Antenna Genius units** lists each unit found on the network and the address
  saved on the Peripherals page. Select one and click **Connect** to switch to it.
  Its address replaces the saved one once it connects; AetherSDR asks first if the
  saved address belongs to a unit not found on the network. A unit that needs an access code must be connected
  on the Peripherals page the first time. The list stays usable if the connection drops
  while the window is open.
- **Advanced** — band protection, in-band port, settings file, reboot and factory
  reset. Band protection inhibits the second port when both are on one band.
  Turn it off for diversity reception, and back on for SO2R.

**Apply** sends only what changed, then reads the settings back and names any the
device did not keep. Settings cannot change while a port is transmitting: if one
starts during Apply, the remaining changes are not sent. A network change goes
last, once the others are read back. If you close the window during Apply, it
closes when Apply is done, or stays open to show a problem. Apply asks before it
removes output groups or outputs, or changes network settings.

After you change the remote access code, enter the new code on the Peripherals
page too, or the next remote connection is refused.

Firmware upgrades and the utility's keyboard shortcuts for antennas stay in the
4O3A Windows utility.

### Moving settings with a file

**Import…** and **Export…** on **Advanced** use the settings file of the 4O3A
Windows utility (version 4.1.19). The file holds antenna names and band
permissions, bands, output groups and outputs.

- **Export…** saves the settings last read from the device. Changes you have not
  applied are not included.
- **Import…** fills in the pages. Nothing is sent until you click **Apply**.
  Output groups and outputs on the device that the file does not list are cleared
  from **In use**, so **Apply** removes them. The window says how many, and
  **Apply** asks first.
- Import leaves these unchanged: device name, in-band port, band protection,
  radio ports, stacking, network settings, the remote access code and hotkeys.
  The file holds antenna hotkeys but not output hotkeys.
- Files that use relay 32, or that come from a stacked pair, are not supported.

Before importing the first output groups into a device, click **Initialize
Outputs…** on **Outputs**.

## Setting up a TGXL

**TGXL Setup…** on the Tuner Genius XL page edits the settings stored in the
tuner while it is connected directly. See
[Setting up a TGXL](./tgxl-tuner-control.md#setting-up-a-tgxl).

## Reference

### Device types and defaults

| Device | Connection | Default port |
|---|---|---|
| Tuner Genius XL | TCP, address reported by the radio or entered manually | 9010 |
| Power Genius XL | TCP, address reported by the radio or entered manually | 9008 |
| Antenna Genius | TCP; also found by UDP broadcast on the LAN | 9007 |
| ShackSwitch | TCP (Antenna Genius protocol); always port 9007 | 9007 |
| ACOM Amplifier | Serial (9600 8N1) or a ser2net host in raw mode | 7000 |
| SPE Expert Amplifier | Serial (115200 8N1) or a ser2net host | 7000 |
| VK3AMP Amplifier | TCP control, UDP telemetry | 5005 (UDP 5010) |
| Elecraft KPA1500 | TCP or UDP | 1500 |
| RF-KIT Amplifier | HTTP (REST/JSON) | 8080 |
| LP-100A Meter | Serial (115200 8N1), a ser2net host in raw mode, or the radio's USB port (Radio USB) | 2000 |
| LP-500/700 Meter | USB HID on this computer | — |
| Passive amplifier (no data link) | None; its output is estimated ([Amplifiers](./amplifiers.md#using-a-passive-amplifier-no-data-link)) | — |

### LP-100A diagnostics

Check the LP-100A warnings in **Help → Support & Diagnostics...**. The
no-data warning includes the age of the last poll accepted by the transport,
or says that no poll has been sent since connecting. Acceptance means the
transport queued the byte; it does not confirm delivery to the meter.

When valid records resume, a warning reports how long the silence lasted.
The warning pair survives reconnects to the same endpoint. Changing the host,
port, serial device or connection mode starts a new diagnostic session.
Changing the computer's clock does not delay LP-100A polling, gauge-range
changes or no-data warnings. These timers follow elapsed time, so a clock
correction does not require reconnecting the meter.

### Settings

The TGXL, PGXL, Antenna Genius and ShackSwitch addresses keep their own keys
(`TGXL_ManualIp`, `PGXL_ManualIp`, `AG_ManualIp`, `SS_ManualIp` and the
matching port keys). The device list, **Reconnect automatically**, the
per-device toggles (`Peripherals.<id>.AutoConnect`, ids `tgxl`, `pgxl`, `ag`,
`shackswitch`) and the ACOM, SPE, VK3AMP, KPA1500, RF-KIT and LP-100A connection
settings live in the `Peripherals` document in `AetherSDR.db`. Access codes
live only in the OS keychain. See [Settings and Backups](./settings-and-backups.md).

## Known issues

- The AMP applet stays hidden for a PGXL connected directly by its IP address unless the radio also reports the amplifier ([#6010](https://github.com/aethersdr/AetherSDR/issues/6010)).
- A PGXL reached directly over the internet accepts its access code, shows Connected, then drops straight away ([#6222](https://github.com/aethersdr/AetherSDR/issues/6222)).
- TUNE can fail on a remote FLEX-8600 while the Genius peripherals are connected in AetherSDR ([#6001](https://github.com/aethersdr/AetherSDR/issues/6001)).
- MEffA is not restored when AetherSDR starts; turn it on again each session ([#5956](https://github.com/aethersdr/AetherSDR/issues/5956)).
- The Antenna Genius applet can show a band on Port A that the device did not report, taken from the active slice ([#6151](https://github.com/aethersdr/AetherSDR/issues/6151)).

## Troubleshooting

### The tuner or the applet shows no antenna for transmit

No antenna is permitted for transmit on the current band, or the port follows no
radio.

1. Open **AG Setup…** (see
   [Setting up an Antenna Genius](#setting-up-an-antenna-genius)).
2. On **Antennas**, allow **Transmit** and **Receive** for the band.
3. On **Radio Ports**, choose the FlexRadio and its antenna connector.
4. Click **Apply**.

### Import says "Nothing imported"

The file is damaged, is not from the 4O3A Windows utility version 4, or does not
fit this Antenna Genius. The message names the first problem.

1. Export the file again from the utility or from AetherSDR.
2. Check that both devices have the same number of antennas.
3. Click **Import…** and choose the new file.

### A device shows "Authorization blocked"

Repeated failures with the saved access code have blocked the device.

1. Select the device in **Settings → Radio Setup... → Peripherals**.
2. Type the correct code in **Auth. Code**.
3. Click **Connect**. The new code replaces the saved one once the device
   accepts it.

### A device keeps reconnecting after Remove

Remove does not stop discovery, so a device the radio or the network reports
connects again.

1. Keep the device's row in the list (add it again if you removed it).
2. Turn off **Connect directly when available** (TGXL, PGXL) or **Connect
   automatically** (Antenna Genius, ShackSwitch).

### Remove says "Saved code remains in keychain; retry Remove"

The system keychain refused to delete the stored code, so the row stays.

1. Make sure the keychain is unlocked.
2. Click **Remove** again.
3. If Setup reports the deletion as unconfirmed, close and reopen Setup, then
   retry.

### The address and port fields cannot be edited

The fields are locked while the device is connected.

1. Disconnect the device.
2. Change the address or port, then click **Connect**.

## See also

- [Radio Setup](./radio-setup.md)
- [Amplifiers](./amplifiers.md)
- [TGXL Tuner Control](./tgxl-tuner-control.md)
- [KAT500 Tuner Control](./kat500-tuner-control.md)
- [KXPA100 Amplifier and Tuner](./kxpa100-amplifier-control.md)
- [ShackSwitch](./shackswitch.md)
- [Green Heron Everyware](./green-heron-everyware.md)
- [AetherSweep](./aethersweep.md)
