---
title: "Networked Icom"
slug: "/networked-icom"
description: "AetherSDR can operate Icom transceivers that have a built-in network connection, using Icom's CI-V commands over the RS-BA1 network protocol."
status: "Supported"
applies_to: ["Networked Icom (IC-705 and IC-7300MK2 supported; other models experimental)"]
---

:::info[Status]

**Status:** Supported · **Applies to:** Networked Icom (IC-705 and IC-7300MK2 supported; other models experimental)

:::

AetherSDR can operate Icom transceivers that have a built-in network connection, using Icom's CI-V commands over the RS-BA1 network protocol. No Icom software and no USB cable are needed.

The **IC-705** and **IC-7300MK2** are supported and show no EXPERIMENTAL badge. Every other Icom shows the **EXPERIMENTAL** badge in the title bar and an "Experimental radio support" notice when you connect. See [Supported Radios](./supported-radios.md) for the full hardware list.

## Where to go next

- [Before You Transmit](./before-you-transmit.md) and [TX Controls](./tx-controls.md).
- [TCI Server](./tci-server.md) and [WSJT-X Integration](./wsjt-x-integration.md): FT8, WSPR and other digital modes.
- [Aetherial Audio](./aetherial-audio.md): the transmit audio chain, with PC Audio on.
- [CWX Panel](./cwx-panel.md): CW text through the radio's own keyer (CWK).
- [CW Decoder](./cw-decoder.md), [RTTY Operation](./rtty-operation.md) and [AetherModem Packet Radio](./aethermodem-packet-radio.md).
- [Memory Channels](./memory-channels.md): the shared bank, with import from the radio.
- [USB Control Surfaces](./usb-control-surfaces.md): the Icom RC-28 remote encoder.

## Models

| Model | Network | Status |
|-------|---------|--------|
| **IC-705** | Wi-Fi | **Supported** |
| **IC-7300MK2** | Built-in Ethernet | **Supported** |
| **IC-7110** | Wi-Fi | **Experimental, receive-only**: MAIN tuning and one MAIN/SUB scope. **Not hardware-confirmed.** |
| **IC-9700** | Ethernet | **Experimental**: works, with read-only memories |
| **IC-7610, IC-7760** | Ethernet | **Experimental**: initial MAIN/SUB bring-up, hardware qualification pending |
| **IC-7851** | Ethernet | **Experimental**. MAIN/SUB 689-bin scope, SUB controls, calibrated meters, Basic FM tone/TSQL and memory import. Shares CI-V identity with IC-7850. RF transmit unverified. |
| **IC-905** | Ethernet | **Experimental**: listed in the model chooser, not verified |

The original IC-7300 has no network port and is not in the model list.

## Setup

### On the radio

Enable network (remote) control and create a network user name and password. AetherSDR uses the radio's three UDP ports, which start at 50001 by default (control, CI-V, audio). Connect the IC-705 or IC-7110 to your Wi-Fi network. The IC-7300MK2 and IC-9700 use Ethernet.

### Connecting

To add a radio, open **File → Connect to Radio...**, choose **+ Add radio by IP** and set **Radio type:** to **Icom (network)**. The form gains these rows:

<img src="/img/screens/connect-icom-rows.png" width="912" alt="Radio IP address group with Radio type: Icom (network), Radio IP: 192.0.2.30, empty Icom user and Icom password fields, Icom ports: Standard (50001–50003), Icom CI-V: Auto-detect (recommended), Network Diagnostics and Connect by IP buttons, and an Advanced: choose the VPN source path expander." />

*Connect by IP with Radio type set to Icom (network): the Icom user, password, ports and CI-V rows appear.*

| Row | What to enter |
|-----|---------------|
| **Radio IP:** | The radio's IP address or host name. |
| **Icom user:** | The network user name configured on the radio. |
| **Icom password:** | The network password configured on the radio. It is stored in the operating system's credential store, never in the settings file, and only after a successful connect. |
| **Icom ports:** | **Standard (50001–50003)**, or **Custom NAT ports...** with a **First UDP port:**. AetherSDR uses that port and the next two. Different port triplets let you reach several radios behind one NAT router. |
| **Icom CI-V:** | **Auto-detect (recommended)** asks the radio for its own CI-V address. You can also pick a model from the list, or **Custom...** and type a hex **CI-V address:** (for example `A2`, from the radio's MENU > SET > Connectors > CI-V). A wrong address prevents the app from identifying the radio and enabling frequency readback, the panadapter, receive audio or transmit. |

Choose **Connect by IP**. After a successful login, the radio appears in your selected location. Next time, select it in the chooser and click **Connect**. With **Auto-detect (recommended)**, AetherSDR identifies the IC-705 by CI-V. The model list also offers **IC-705 — A4** for its factory address. If the handshake fails, the message names the target and the likely cause.

For an automated login with a fresh profile, set `AETHER_ICOM_USERNAME` and `AETHER_ICOM_PASSWORD` before starting AetherSDR. A saved user name takes precedence. AetherSDR uses the environment password only if the password field is empty, the connection has no saved credential of its own, and no matching legacy password is already loaded. AetherSDR never saves the environment password. Supply it again on the next launch.

### Wake and standby

Open **Startup and connection preferences** near the bottom of the Connect to Radio window. **Wake Icom on connect** is off by default. When enabled, AetherSDR sends one wake request if an IC-705, IC-7300MK2, or IC-9700 in standby doesn't answer identification. This checkbox never puts the radio to sleep on disconnect. For a custom CI-V address, pick the model in **Icom CI-V:** so AetherSDR knows which radio to wake.

**Enter standby on Disconnect** is a separate preference and is off by default, including after an upgrade with wake enabled. It applies to the IC-705 over Wi-Fi and the IC-7300MK2 and IC-9700 over Ethernet. Set the radio's **Power OFF Setting (for Remote Control)** to **Standby/Shutdown**. On the IC-9700, find this setting under **SET → Network**. If you select **Shutdown only**, AetherSDR disconnects and leaves the radio on.

Disconnect immediately clears buffered CW text. AetherSDR checks the power setting and verifies receive state while it still controls the radio. If another disconnect interrupts the wait for the power acknowledgement, AetherSDR reports standby as unconfirmed. If those checks fail or the radio is transmitting, disconnect completes and the status message explains why standby was skipped. Enable **Wake Icom on connect** to wake the radio on your next connection. The IC-705 must stay on Wi-Fi in standby for that wake request to reach it.

<img src="/img/screens/connect-icom-standby.png" width="760" alt="Startup and connection preferences with Wake Icom on connect checked and Enter standby on Disconnect unchecked." />

*Wake on connect and standby on Disconnect have separate checkboxes.*

## Using a Networked Icom

AetherSDR treats an Icom differently from a FlexRadio:

- **The radio is authoritative.** It remembers its own frequency, mode and filter. AetherSDR reads the radio's state and levels when it connects and never pushes saved state onto it. For supported models it initializes the scope mode as described under [Panadapter scope modes](#panadapter-scope-modes), and routes voice and data modulation inputs over the network for the session as described under [PC Audio and data modes](#pc-audio-and-data-modes).
- **Unknown models fail closed.** Each verified model has its own command profile. A control that has not been proven on a model is hidden, and a radio AetherSDR does not recognize gets no panadapter and no transmit, rather than guessed defaults.

What you can do:

- **Panadapter** from the radio's own scope. A recognized model with scope support has **one panadapter**, and the dual-receiver IC-7610, IC-7760 and IC-7851 have **two**, one for MAIN and one for SUB (see [below](#ic-7610-ic-7760-and-ic-7851)). Until the model is identified, or if it has no supported scope, its capacity is zero: **Tools → Add Panadapter...** is unavailable, and the status-bar **Add Panadapter** shortcut reports the capacity limit without opening the layout chooser.
- **Receive and transmit:** RX audio, transmit, RF gain, preamp and attenuator (each separate from the display's RF gain), AF gain, TX monitor, VOX, RIT/XIT, manual notch and the ATU on models that have one. TUNE power changes made during a tune are kept. The RX noise blanker works at slice level. The ANT panel dims WNB on Icom radios that lack a panadapter-wide blanker.
- **Filters:** the radio's real IF width is read back, the filter buttons are ordered narrow to wide for the mode, twin PBT is supported, and TX low/high cut follow what the model supports. On receivers with saved FIL slots, dragging a passband edge, a CAT or TCI width change, and a memory recall that sets a passband can update the saved width. On single-receiver models such as the IC-705, pressing a **FIL** button can also restore the factory width for that slot. Adaptive RX fitting is unavailable on those receivers to protect their stored widths.
- **Status bar:** the radio's **Network Radio Name** (the name set in its network settings) is shown, separate from model and callsign.
- **Radio Health** (**Tools → Radio Health...**) shows the radio's modulation inputs and levels.
- **Decoders:** the CW decoder opens in CW. The AetherClock decoder is available. In the radio's native **RTTY** and **RTTYR** modes, set mark and shift on the radio. AetherSDR has no readback of those tones, so the controls are dimmed, the panadapter shows the carrier, and the two-tone indicator and automatic RTTY decoder stay off.
- **Memory channels** use AetherSDR's shared bank on this computer, and the radio's own memories can be read in on models that support it. The IC-9700's radio memories are read-only.

### Panadapter scope modes

The IC-705's receive attenuator offers OFF and 20 dB below 74.800000 MHz. The ATT button is dimmed until the radio confirms its frequency and at or above 74.800000 MHz. Returning to a supported band refreshes the button from the radio.

The panadapter is the radio's own scope, and the radio owns the scope mode. On the IC-7300MK2, the IC-705 (firmware 1.20 or later) and the IC-9700 (firmware 1.30 or later) the **Scope** row in the Display panel offers the radio's three modes:

| Mode | What the window does |
|---|---|
| **Scroll-F** | The window stays put while you tune inside it, like a FlexRadio panadapter. Click to tune in place, drag the panadapter to pan the window, and the window follows the tuned frequency when it reaches an edge. This is the mode AetherSDR starts in. |
| **Fixed** | The window is one of the radio's stored Fixed Edges presets and does not move on its own. |
| **Center** | The window is centered on the tuned frequency and moves with every tune. Dragging the panadapter retunes the radio. |

**At connect, AetherSDR reads the radio's scope mode and edge preset.** A radio found in Scroll-F or Fixed is left exactly as it was: nothing is written. A radio found in Center is switched to Scroll-F once per session, so the panadapter never starts slaved to the VFO. Picking Center in the Display panel is honored for that session, and the next connect initializes Scroll-F again. Picking Scroll-F or Fixed is written to the radio and stays across reconnects.

**AetherSDR's window is the radio's Fixed Edges preset 4.** In Scroll-F and in Fixed chosen from the Display panel, every pan and zoom rewrites preset 4 for the band segment you are on; presets 1–3 are never written. If the radio is in Fixed on one of presets 1–3 (chosen on its front panel), the panadapter shows that preset as it is, no Scope button is lit, and a drag or zoom is refused with the view put back; click **Fixed** to switch the radio to preset 4 with the same window, after which the window is yours to pan and zoom. In Scroll-F on one of presets 1–3, the radio stays on that preset until the window first has to move: a drag or zoom in AetherSDR, or a dial move that reaches the edge of the window, switches the radio to preset 4 and writes there. The window cannot cross one of the radio's band-segment boundaries (for example 8.000 MHz on HF), so near a boundary it shifts rather than centers.

When you move the window again before the radio has shown an earlier move, the panadapter keeps showing the latest window you asked for until the radio shows it or the wait runs out. A sweep of that window is believed only after the radio has shown every earlier move AetherSDR sent, or 300 ms after the last of them was sent, because an older sweep can show the same window. In Scroll-F the radio's own scrolling is not shown while the panadapter waits. If the radio keeps showing a different window, the wait ends 1 second after the last move was sent, so a scroll can be held back that long.

[Lock view](./panadapter-controls.md#lock-view) is available in Scroll-F and Fixed, and dimmed in Center.

Tuning works the same way as on other radios: click, drag the tuned-frequency marker, scroll the wheel, type a frequency, or recall a memory. A tune that leaves the window brings the window with it. The original IC-7300 has Center only, and the Scope row is dimmed with that reason. On the IC-9700 the panadapter follows the scope selected on the radio. With **SUB** selected, it shows SUB's spectrum and waterfall and preserves SUB's scope mode. If the operating VFO is on another band, bringing that VFO into view leaves SUB's window in place. Tap the **MAIN/SUB** badge on the radio's spectrum scope to change the displayed receiver. In Dual scope the panadapter follows one receiver.

### PC Audio and data modes

When connected to a supported networked Icom while the transmitter is confirmed idle, AetherSDR reads the radio's current modulation inputs first and selects the model's network source (**WLAN** on the IC-705; **LAN** on the IC-7300MK2, IC-9700, IC-7610, IC-7760 and IC-7850/7851):

- **DATA OFF MOD** (voice) is moved to the network source when **PC Audio** is on. With **PC Audio** off at connect, **DATA OFF MOD** is left alone.
- **DATA MOD** (digital modes) is moved to the network source on single-receiver models (IC-705, IC-7300MK2 and IC-9700). On dual-receiver models with **DATA1–3 MOD** (IC-7610, IC-7760 and IC-7850/7851), only the **DATA** input used by the transmitting receiver is changed, when a DATA mode is active; on those three models, automatic modulation routing follows their CI-V guides and is **not hardware-confirmed**.
- Any input already set to **WLAN** or **LAN** is left untouched and is not changed at disconnect.
- On orderly disconnect, including app quit and before standby, AetherSDR waits for the transmitter to be idle. It checks each input it changed and restores the original value only if the radio still reports the network source. It checks for idle again immediately before each restore and reads back each restored value. The originals stay in memory for this session only.
- If you change an input on the radio's front panel or from another app during the session, AetherSDR stops owning that input, will not automatically change it again in that session, and will not overwrite it on disconnect.
- If a write is refused, a restore cannot be confirmed, or the network link drops mid-session, AetherSDR warns naming the affected input and the front-panel menu (**MENU > SET > Connectors > MOD Input**, where both **DATA OFF MOD** and **DATA MOD** / **DATA1–3 MOD** can be restored).
- To keep physical inputs (**MIC**, **USB**, **ACC**) unchanged for a specific radio, clear **Automatically select network modulation input (LAN/WLAN)** under **Radio Setup → Audio** while connected to that radio (on by default, stored per radio). This cancels pending automatic changes. Inputs already switched to the network source are still checked for restoration at disconnect. If a modulation input still needs the network source after an opt-out or a refused write, AetherSDR names the control or front-panel menu that fixes it.

The **PC Audio** toggle controls whether this computer supplies voice audio. Clicking **PC Audio** on selects the network source in **DATA OFF MOD**. Clicking it off restores the previous input (or **MIC** if none was captured). If you change the input on the radio and then turn **PC Audio** on again, AetherSDR uses your latest input for restoration. Clicking **PC Audio** never changes **DATA MOD**. On a model without a modulation profile, automatic setup and the toggle refuse.

**DIGU**, **DIGL**, **DFM** and **DAM** set the radio's DATA flag, so transmit audio comes from the computer, not the microphone. If the radio's modulation input is wrong, AetherSDR tells you what to change.

**RTTY** and **RTTYR** select native FSK with DATA off. The receive filter is below the carrier in RTTY and above it in RTTYR. Changing the width or dragging the RX EQ cutoffs keeps the filter on that sideband.

With PC Audio off, the Aetherial Audio TX controls are replaced by a note that names the fix.

### FT8, WSPR and other digital modes

WSJT-X and similar programs work through the [TCI Server](./tci-server.md): FT8 decoding and PSK Reporter spotting, and WSPR transmit (proven on air from an IC-7300MK2). The built-in AX.25 modem can transmit on an Icom too. DAX is not available on an Icom.

### CW text: CWK

Click **CWK** in the status bar to open the [CWX Panel](./cwx-panel.md). The radio's CI-V keyer sends the text. In CW mode the radio transmits it when **BK-IN** is on or the radio is already transmitting.

**Setup** shows the radio's [eight CW memories](./cwx-panel.md#icom-cw-memories) (**M1–M8**, mapped to **F1–F8**). Each editor stays dimmed until the radio reports its text. A memory longer than 30 characters is shown in full and is read-only. **CWK** cannot send it.

The IC-705 and IC-7300MK2 support **CWK**. On the original IC-7300, IC-9700, IC-7610, IC-7760, IC-7850/7851 and IC-905, CWK is experimental and follows Icom's CI-V guides. It is **not hardware-confirmed** on those models. The receive-only IC-7110 has no CWK.

The **Pitch**, **Speed**, and **Breakin** controls on the **P/CW** applet use the radio's CW settings. On the receive-only IC-7110, **Pitch** adjusts the receive tone from 300 to 900 Hz in 5 Hz steps.

On MAIN/SUB radios, wait for the **TX** receiver, frequency and CW mode to be confirmed before sending. Changing the transmit receiver cancels text still waiting in AetherSDR. Press **Escape** to stop the radio's keyer.

### FM repeaters and XFC

The FM controls set tone, duplex and offset where the model supports them. On an Icom, the FM **REV** button becomes **XFC**, a momentary transmit-frequency check; it always releases when hidden or on disconnect. The IC-705 and IC-9700 support the extended tone registers, including DTCS. When you recall a duplex memory on these radios, a stored offset of zero clears the previous offset. A simplex recall keeps the current offset. Recall changes only the tone registers used by the selected access mode.

On the IC-7300MK2 and IC-7851, use **TONE** for transmit CTCSS or **TSQL**
for tone squelch. The radio uses two separate switches. AetherSDR turns the
other switch off before enabling the one you select. These models use the
basic registers and offer no DTCS controls. The IC-7300MK2 offset controls
are disabled.

On the IC-705, IC-9700 and IC-7300MK2, the automation bridge can report
`freq` as `NOT-TESTED` during `controls scrub`. This protects your repeater
settings. In FM, the frequency check runs only after the radio confirms
tone access is off. If a setting is still being confirmed, wait for the
radio to update before running the check again.

On radios that keep repeater duplex active across modes, **DUP+** or
**DUP−** appears beside the VFO frequency when the FM controls are hidden.
Hover over the badge to check the transmit frequency when the offset is
known. Click the badge to request simplex. Changing modes alone leaves the
radio's duplex setting alone. Amplifier and tuner frequency tracking includes
the active shift even outside FM.

Outside FM, AetherSDR checks for a held **XFC** button about once a second.
A brief press between checks can go unseen. On the IC-705 and IC-9700, a
front-panel change to duplex direction or offset can take about 12 seconds
to appear outside FM.

### Antenna tuner

During a tune, AetherSDR checks tuner status about once a second, including
while transmitting. On the IC-705 and IC-7300MK2, if the radio refuses a status
check while idle, AetherSDR checks again in about a minute. You can still use
**ATU** during that wait. AetherSDR never starts a tune automatically to retry
a status check.

### Controllers

The Icom RC-28 remote encoder is supported (**Settings → Controllers → Icom RC-28 Remote Encoder...**); see [USB Control Surfaces](./usb-control-surfaces.md).

## Reference

### IC-7300MK2

- Choose a transmit bandwidth from the radio's table, a CW speed from 6 to 48 WPM and a CW pitch in 5 Hz steps.
- The speech processor button reads **COMP**, and its slider is the radio's own COMP level, 0–10, with a numeric readout.
- Squelch works in CW and data modes. The panadapter squelch line uses the MK2's measured scale in SSB, CW, AM and data modes. FM, DFM and WFM have no squelch line. **Auto SQL is not available** on the MK2.
- Basic FM tone and tone squelch (TSQL) are available. Repeater offset controls are disabled.
- VOX delay is supported alongside VOX enable and gain. AGC threshold, AGC Off and AM carrier are disabled. TUNE is refused in CW and CW-R.
- Switching on ATT turns off the preamp and vice versa. Both buttons follow the radio readback.

### IC-705

- AetherSDR checks the radio's squelch, CW pitch, key speed and active transmit bandwidth about every three seconds. Allow a few seconds for front-panel changes to appear.
- On the IC-705, the preamp cycles through **OFF**, **P.AMP1** and **P.AMP2** below 74.800 MHz. At 74.800 MHz and above it toggles **OFF** / **P.AMP1**. The choices follow the radio's reported frequency; until that frequency is known, only OFF and P.AMP1 are offered. Changing ranges does not change the radio's preamp setting; its readback takes priority over routine meter polling. After reconnecting, S-meter readings wait for the radio's frequency so they use the correct HF or VHF reference.
- 2 m and 70 cm are available alongside HF.
- The speech processor button reads **COMP**, with a 0–10 slider and a numeric readout, as on the MK2.
- **WFM** (broadcast FM) is receive-only.
- GPS location and NTP time controls. The power gauge uses a QRP scale.
- FM repeater duplex, offset, CTCSS (TX and RX), and DTCS settings update from radio readback, with a delayed confirmation read for slow repeater registers.
- Saved connections preserve host names across reconnects (see [Manual Connection](./manual-connection.md)).
- AetherSDR warns if the radio's MOD Input is not WLAN.

### IC-7110

In **Connect by IP**, the **IC-7110 region** row shows when **Icom CI-V:** is **Auto-detect (recommended)** or **IC-7110**. Set it to the radio's market and save or connect; AetherSDR remembers the region for that host and port. Choosing another model, or **Custom...**, hides the row and keeps the saved region. The factory CI-V address is `BA`. The radio's identity reply activates the receive-only profile.

| Radio region | Receive tuning in AetherSDR |
| --- | --- |
| United States | 30 kHz–148 MHz and 420–450 MHz |
| Europe | 30 kHz–146 MHz and 430–440 MHz, including a **4 m** band button for 70 MHz |
| Japan / other / unknown (default) | 30 kHz–146 MHz and 430–440 MHz |

These limits apply to tuning from AetherSDR. The slice follows the frequency the radio reports, and the status bar warns once per connection if it falls outside the selected region's limits. Full US and European receive ranges still need hardware confirmation. [US amateur allocations](https://www.arrl.org/frequency-bands) · [Icom's European 70 MHz variant](https://www.icomjapan.com/news/4765/) · [IARU Region 1 band plans](https://www.iaru-r1.org/on-the-air/band-plans/) · [Icom Japan receiver specifications](https://www.icom.co.jp/lineup/products/IC-7110/?open=4)

AetherSDR opens one slice for MAIN's selected VFO. With the scope on MAIN you can tune it and select its mode and filter preset. The front panel can remain focused on SUB. Choose the scope source on the radio, or use `civ scopesource main` or `civ scopesource sub` on the automation bridge. When you select SUB, the status bar identifies the preview and the panadapter shows SUB's spectrum and waterfall. Return the scope to MAIN to tune in the app.

The bridge commands `civ dualwatch on` and `civ dualwatch off` request Dualwatch changes, and `civ profile` reports the state the radio confirmed. Switching the scope to SUB with Dualwatch off still needs hardware confirmation. The radio can mute SUB when both frequencies use the same RF group. Independent SUB tuning, separate receiver audio and transmission await hardware qualification.

For speaker audio, select **AF** in the radio's **Wi-Fi AF/IF Output** menu. AetherSDR waits for that setting before playing the mono station audio. The IC-7110 profile leaves per-receiver TCI audio unavailable until the Wi-Fi channel mapping is verified.

### IC-9700

- AetherSDR receives mono audio from the IC-9700. The **L/R** balance slider is dimmed in both the **RX** applet and the slice flag's **Audio** tab.
- The **Mode** selector offers **USB**, **LSB**, **CW**, **CWL** (reverse CW), **AM**, **DAM**, **FM**, **DFM**, **DIGU**, **DIGL**, **RTTY** and **RTTYR** for the radio.
- Three bands with their own power ceilings (100 / 75 / 10 W).
- CTCSS (TX and RX), DTCS, dial-lock sync, supply voltage, PA drain current, continuous compression and LAN MOD level. The **COMP** slider runs 0–100, with a numeric readout.
- If CI-V stalls, AetherSDR tries a bounded automatic recovery before a full reconnect.
- Its MAIN/SUB dual-receiver layout is not modeled.

### IC-7610, IC-7760 and IC-7851

At connect, AetherSDR waits for the first scope report from **MAIN**.
If MAIN is in Center, AetherSDR switches it to Scroll-F once. Fixed and
Scroll-F stay as selected. You can choose Center again for the rest of the
session. Open a second panadapter to show **SUB**. AetherSDR enables
Dualwatch if needed and initializes SUB to Scroll-F.
Each pan uses its radio's native 689-bin scope, with the same frequency edges
for spectrum and waterfall. Opening SUB preserves MAIN's selected scope mode
and both receiver frequencies. Reopening SUB retains its last scope mode.

With **CI-V Transceive** enabled, AetherSDR follows the tuning knob once the
radio confirms which receiver is moving. When you stop, AetherSDR checks both
receivers again. Without recent Transceive updates, it checks the frequency
and mode every two seconds for MAIN and active SUB, and every four seconds
for an inactive SUB.

Closing SUB removes its local audio and returns MAIN's default monitor to both
speakers. If opening SUB enabled Dualwatch, closing it turns Dualwatch off after
radio confirmation. A Dualwatch setting explicitly enabled by the operator is
preserved. Stereo receive transport stays negotiated while only MAIN is visible.

In Scroll-F, dragging the spectrum or waterfall background moves the native
window while keeping the VFO inside it. Zoom changes its native width. Fixed
mode allows moving the window away from the VFO; Center mode drag tunes the VFO.
Window gestures temporarily borrow separate edge-preset slots for MAIN and SUB,
reading their contents before any write. A second move made before the radio
shows the first is handled as on the other models: each pan keeps the latest
window you asked for until the radio shows it or the wait runs out. Normal
disconnect waits for readback of the saved presets and selections before
closing the transport. The wait ends when there are no more replies to
expect, after five seconds without a matching reply, or after twelve seconds
in total. If the connection drops or the wait times out, some presets or
selections may remain changed.

The IC-7851 profile targets the modern 689-bin / 200-unit format documented in
the firmware 1.40/1.41 supplements. CI-V identity does not provide an exact
firmware version or distinguish IC-7850 from IC-7851. The connected tab and
status bar use the identified model after the CI-V reply arrives. On the
IC-7851, AetherSDR provides a calibrated S-meter, a 3-position preamp (**OFF**, **P.AMP1**, **P.AMP2**),
an 8-step attenuator (**OFF** and **3 dB** through **21 dB** in 3 dB steps),
per-receiver SUB controls over CI-V `29 01` (AF gain, RF gain, squelch, AGC,
preamp, attenuator, NR, NB, ANF, manual notch, and Basic FM tone/TSQL), dial
lock, and read-only memory import (channels 1–99). The IC-7851 remains
experimental pending RF transmit qualification.

When recalling an imported IC-7851 memory, AetherSDR sends the saved mode,
filter and DATA variant (off, D1, D2 or D3) to the selected receiver. Split,
PSK and PSK-R entries are display-only. If a connection drops during memory
sync, reconnect and choose **Sync Memories** again.

Use **MAIN** for RIT and XIT. The radio has a single offset register shared
by both functions. AetherSDR rejects adjustments from SUB, including when
SUB is the active slice.

Select **AF** under the radio's **LAN AF/IF Output** menu for PC listening.
AetherSDR requests this setting early in startup and waits for AF before playing
audio. It reports a confirmed IF selection immediately. If the setting is still
unknown five seconds after AetherSDR sends the query, it warns once. Check the
radio menu and CI-V connection. A later AF reply resumes audio without reconnecting.

Stereo LAN receive audio is split into separate decoder feeds and a speaker mix.
The MAIN and SUB volume sliders now set the corresponding radio AF gains.
The sliders follow the values reported by the radio. Mute and balance still
adjust the local monitor, which applies no additional per-slice volume scale.
Use the main app volume to adjust computer playback. The effect of the radio
AF setting on LAN audio has not been verified on hardware.
The lab IC-7851 sends MAIN on the left and SUB on the right. This channel
order still needs verification on the IC-7610 and IC-7760.
The shared stereo playback queue prefills 200 ms and uses a 400 ms buffer cap
(or your larger configured cap) to absorb network replay and delivery bursts.
Both channels refill together after starvation. Decoder feeds remain before
the playback buffer and local monitor controls.
With a custom CI-V address, explicitly choosing the radio model requests stereo;
a mono connection warns that SUB audio is unavailable.

There is one transmitter and one outgoing mono audio stream. Selecting SUB for
tuning leaves transmit routing unchanged. The radio's split setting determines
the transmit receiver. The VFO card's **TX** button selects MAIN (split off) or
SUB (split on) without keying PTT. The card changes after radio readback, and
keying waits while the selection is unconfirmed. Actual transmit frequency is read back from the
radio. DATA1, DATA2 and DATA3 have separate radio modulation settings; while
idle and not opted out, AetherSDR automatically switches only the **DATA**
variant active on the transmitting receiver to **LAN** when first used and
restores it on orderly disconnect (automatic modulation routing on the IC-7610,
IC-7760 and IC-7850/7851 follows their CI-V guides and is **not
hardware-confirmed**). **PC Audio** changes DATA
OFF input only. Radio Health names the active DATA variant;
the source warning checks that variant, so D1 on USB does not imply D2 is also
on USB. **IC-7760 transmit is enabled from its CI-V guide using the shared
IC-7610 transmit path; it is not yet confirmed on hardware.** The IC-7851
receive and TX-selection checks do not establish RF transmit qualification
for any of these models. The IC-7851 transmit bandwidth and **XFC** controls
follow the CI-V guide and have not been confirmed on hardware.

Use the VFO card's antenna picker to change the selected connector while
receiving. MAIN and SUB each display the radio's confirmed antenna. The TX
picker follows the confirmed transmit receiver, and changing its port can
also change that receiver's antenna. The IC-7610 supports ANT1 and ANT2.
The IC-7760 and IC-7851 support ANT1 through ANT4 when enabled on the radio.
RX-ANT appears when the radio's connector configuration allows it. On the
IC-7851, ANT4 configured for receive only is selected as **RX-ANT** and the
underlying ANT1, ANT2, or ANT3 remains the transmit connector. The radio's
front-panel changes and band recalls update the pickers automatically.
If receive status is unknown, stale, or keyed, the radio keeps its current
antenna. Once receive status is confirmed, select the port again. A split
change also cancels a pending TX picker selection for the former TX receiver.
Antenna routing follows Icom's CI-V guides and is not yet hardware-confirmed
on the IC-7610 or IC-7760.

On the IC-7610 (firmware 1.41 or later) and IC-7760, AetherSDR reads the
radio's native **Digital Pre-Distortion (DPD)** state and shows a **DPD**
toggle in the **TX** applet (replacing the **APD** label) once the radio
confirms support. The button reflects the radio's confirmed enable state,
tracks front-panel changes, and follows radio-forced off transitions when you
switch to a mode other than SSB, SSB-D, AM or AM-D, an unadjusted band, or a
frequency outside the adjusted range, without replaying a saved client
preference. DPD calibration stays on the radio. The IC-7851 does not have
native DPD. If older IC-7610 firmware refuses the initial query, AetherSDR
does not offer DPD. After a successful read, a later refusal leaves the last
confirmed state in place and polling continues. DPD control follows Icom's
CI-V guides and has not been verified on IC-7610 or IC-7760 hardware.

On the IC-7851, the attenuator offers **OFF** and 3 dB steps through 21 dB.
The meters use the radio's 200 W power scale, 30 dB compression scale and
15 A drain current scale. The supply gauge shows the 48 V rail with marks
at 44, 48 and 52 V. A reading below the first calibration point shows
zero. ALC stops at 100% at the documented maximum.

Diversity remains unsupported. IC-7610 and IC-7760 support is still experimental.

When a local control client tunes a networked Icom after PTT release, AetherSDR
waits for the key-up command to finish and for the radio to confirm receive.
A fresh CI-V receive report also allows tuning after a short PTT tap that the
radio never reported as transmitting.

### Not available on a networked Icom

- DAX, SmartLink or Multi-Flex.
- Arbitrary extra receivers or panadapters beyond the model’s fixed hardware.
- Anything a model has not been proven to support: those controls are hidden, dimmed with a reason, or refuse with a notice.

## Troubleshooting

### The IC-9700 panadapter shows a flat line near the bottom

On a quiet band the radio can send a full sweep of zeros. The panadapter leaves
5 dB below the scope's lowest level so the trace stays visible. Check the RF gain,
preamp and scope reference level on the radio. If the trace changes when you
adjust the reference level, the scope is still streaming. The IC-9700’s dBm
scale remains an estimate.

### The radio is currently in use by another client

The radio reported a busy session during login.

1. Disconnect the other control application from the radio.
2. If a previous connection ended unexpectedly, give the radio time to release it.
3. Select the radio and click **Connect** again. If the radio rejects the login, check **Icom user** and **Icom password** against the network account on the radio.

### The session drops after the computer wakes up

After a long pause, AetherSDR probes the radio and allows four seconds for a response. If the network is still reconnecting, you may see a message that the radio did not respond after sleep or that a stream stopped responding.

1. Wait for Wi-Fi or Ethernet to reconnect. If you use a VPN, confirm the tunnel is connected.
2. If AetherSDR has not reconnected, open **File → Connect to Radio...**, select the radio and click **Connect**.

### Connected, but no frequency, panadapter, audio or transmit

Check the **Icom CI-V:** address. Receive audio and transmit eligibility wait for the radio's model identification.

1. Disconnect and open **Connect by IP** with **Radio type:** set to **Icom (network)**.
2. Set **Icom CI-V:** to **Auto-detect (recommended)**.
3. If you use **Custom...**, check the address on the radio under MENU > SET > Connectors > CI-V and type it as hex (for example `A2`).

### Audio and radio updates stop after switching applications

An interrupted application shutdown can leave an old network session on the radio. If the radio releases the current audio and CI-V streams while cleaning it up, AetherSDR disconnects and retries the connection automatically.

1. Allow the automatic reconnect to finish. Frequency and other radio state are read again from the radio.
2. When switching applications, disconnect the first application and let it finish before opening the next connection.
3. If the radio continues refusing connections, check that another network client is not still using it.

### Connect by IP fails with a handshake error

If the radio does not respond, check its power and network connection. If it connects but the CI-V or audio stream does not start, check the port shown in the message against the radio’s network settings.

1. Check that network (remote) control is enabled on the radio.
2. Check **Icom user:** and **Icom password:** against the network user configured on the radio.
3. Behind a NAT router, check that **Icom ports:** matches the three forwarded UDP ports.

If a saved Icom timed out, choose **Retry** in the **Connection failed** dialog once the radio is reachable.

### The radio is in standby and does not answer

AetherSDR does not wake the radio unless you ask it to.

1. Tick **Wake Icom on connect** near the bottom of the Connect to Radio window.
2. For a custom CI-V address, also pick the model in **Icom CI-V:**.
3. On an IC-705, make sure the radio is still on your Wi-Fi network in standby; a radio that has dropped off the network cannot be woken.

### Data-mode or voice transmit warns about the modulation input

The radio's **DATA OFF MOD** or **DATA MOD** (**DATA1–3 MOD** on dual-receiver models) input is not set to the network source — for example, because automatic modulation routing is turned off for this radio, a write was refused, or the input was changed on the front panel during the session.

1. For voice (**DATA OFF MOD**): toggle **PC Audio** off and on, or set **DATA OFF MOD** on the radio's front panel under **MENU > SET > Connectors > MOD Input** (**WLAN** on the IC-705, **LAN** on Ethernet models).
2. For digital modes (**DATA MOD** or **DATA1–3 MOD**): **PC Audio** changes **DATA OFF MOD** only. Set **DATA MOD** (or the active **DATA1–3 MOD** variant) to **WLAN** or **LAN** under **MENU > SET > Connectors > MOD Input**, or enable **Automatically select network modulation input (LAN/WLAN)** under **Radio Setup → Audio** and reconnect.
3. If an unplanned network drop left the radio on **WLAN** or **LAN**, restore **DATA OFF MOD** and **DATA MOD** (**DATA1–3 MOD**) from **MENU > SET > Connectors > MOD Input** on the radio's front panel.

## See also

- [Supported Radios](./supported-radios.md)
- [Manual Connection](./manual-connection.md)
- [TCI Server](./tci-server.md)
- [USB Control Surfaces](./usb-control-surfaces.md)
